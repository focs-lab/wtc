#include "WTC/Transforms/LoopPaths.h"
#include "WTC/Transforms/Blocking.h"
#include "WTC/Transforms/OpReading.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCInterfaces.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Demangle/Demangle.h"

#include <map>
#include <tuple>
#include <vector>

using namespace mlir;
using namespace mlir::wtc;

namespace mlir::wtc {

namespace {

struct AtomicName {
    AtomicCall::Kind kind = AtomicCall::None;
    bool library = false;
};

AtomicName readAtomicName(StringRef mangled) {
    AtomicName out;
    if (!mangled.starts_with("_Z")) return out;
    llvm::ItaniumPartialDemangler d;
    const std::string sym = mangledName(mangled);
    if (d.partialDemangle(sym.c_str()) || !d.isFunction()) return out;
    auto take = [](char *s) {
        std::string r = s ? s : "";
        std::free(s);
        return r;
    };
    const std::string scope = take(d.getFunctionDeclContextName(nullptr, nullptr));
    const std::string base = take(d.getFunctionBaseName(nullptr, nullptr));
    StringRef s(scope), b(base);
    // An atomic_ref names its object by a pointer it holds: its members are
    // followed down to std::__atomic_impl, which is handed that pointer.
    if (s.starts_with("std::atomic_ref<") || s.starts_with("std::__atomic_ref<")) {
        out.library = true;
        return out;
    }
    const bool member = s.starts_with("std::atomic<") || s.starts_with("std::__atomic_base<") ||
                        s.starts_with("std::__atomic_float<") || s == "std::atomic_flag" || s == "std::__atomic_impl";
    const bool free = s == "std" && b.starts_with("atomic_");
    if (!member && !free) return out;
    out.library = true;
    if (free) b = b.drop_front(StringRef("atomic_").size());
    b.consume_back("_explicit");
    b.consume_front("flag_");
    if (b == "load" || b == "test" || b.starts_with("operator ")) out.kind = AtomicCall::Load;
    else if (b == "store" || b == "operator=" || b == "clear") out.kind = AtomicCall::Store;
    else if (b.starts_with("compare_exchange_")) out.kind = AtomicCall::Cas;
    else if (b == "exchange" || b.starts_with("fetch_") || b.starts_with("__fetch_") || b == "test_and_set" ||
             b == "operator++" || b == "operator--" || b == "operator+=" || b == "operator-=" || b == "operator&=" ||
             b == "operator|=" || b == "operator^=")
        out.kind = AtomicCall::Rmw;
    return out;
}

AtomicName atomicName(cir::FuncOp f) {
    static thread_local llvm::StringMap<AtomicName> memo;
    auto [it, fresh] = memo.try_emplace(f.getSymName());
    if (fresh) it->second = readAtomicName(f.getSymName());
    return it->second;
}

} // namespace

AtomicCall atomicCall(cir::CallOp call) {
    AtomicCall out;
    cir::FuncOp f = lookupCallee(call);
    if (!f) return out;
    out.kind = atomicName(f).kind;
    const unsigned first = firstRealOperand(call);
    out.object = first;
    out.expected = first + 1;
    if (call.getNumOperands() <= (out.kind == AtomicCall::Cas ? out.expected + 1 : out.object))
        out.kind = AtomicCall::None;
    return out;
}

bool isAtomicLibrary(cir::FuncOp f) { return f && atomicName(f).library; }

} // namespace mlir::wtc

namespace {

// The most paths followed at once, and the most operations over all of
// them: past either, the loop is not read.
constexpr size_t kMaxPaths = 256;
constexpr size_t kMaxSteps = 60000;
constexpr unsigned kMaxDepth = 6;

using Sym = unsigned;  // an expression, by its number
constexpr Sym kNone = 0;

struct Expr {
    enum Kind : uint8_t {
        Constant,  // attr
        Leaf,      // key: a value from outside the iteration
        Start,     // args[0]: what an address held when the iteration, or
                   // since `n` clobbered it, started
        Slot,      // key: a local variable's address
        Read,      // args[0]: an atomic or volatile read of a location, number n
        Fresh,     // n: a value nothing is known of
        Member,    // args[0], n, key: the address of a member, and its record
        Element,   // args[0], args[1]: the address of an element, or a step from a pointer
        Pure,      // key: an operation on args
    };
    Kind kind;
    const void *key;
    uint64_t n;
    llvm::SmallVector<Sym, 2> args;
    bool operator<(const Expr &o) const {
        return std::tie(kind, key, n) != std::tie(o.kind, o.key, o.n)
                   ? std::tie(kind, key, n) < std::tie(o.kind, o.key, o.n)
                   : std::lexicographical_compare(args.begin(), args.end(), o.args.begin(), o.args.end());
    }
};

enum class How { Go, Break, Continue, Leave, Round };

struct Guard {
    Sym cond;
    bool holds;
};
// A location and a value read there, still current as far as this thread
// knows.
struct Seen {
    Sym location, value;
    bool thisTime;  // read in the iteration being judged
};
// An attempt to move a location from a value read there to another.
struct Moved {
    Sym location, from, to;
};

struct State {
    llvm::DenseMap<Value, Sym> vals;
    std::map<Sym, Sym> mem;
    unsigned clobbers = 0;  // times memory other than the function's own variables was written unread
    llvm::SmallVector<Guard, 8> guards;
    llvm::SmallVector<Seen, 4> seen;
    llvm::SmallVector<Moved, 2> moves;
    bool changed = false;  // saw another thread change a location
    How how = How::Go;
    llvm::SmallVector<Sym, 1> yielded;
    Operation *lastAtomic = nullptr;
    llvm::SmallVector<Sym, 4> next;  // a recursion's arguments, for the next time
};

// What an operation other than a call writes, but for the variables of its
// own function.
unsigned writesOfOp(Operation *op) {
    if (auto st = dyn_cast<cir::StoreOp>(op)) {
        if (st.getMemOrder() || st.getIsVolatile()) return LoopPaths::atomics;
        Value a = st.getAddr();
        while (Operation *d = a.getDefiningOp()) {
            if (isa<cir::AllocaOp>(d)) return LoopPaths::nothing;
            if (!isa<cir::GetMemberOp, cir::GetElementOp, cir::BaseClassAddrOp>(d)) break;
            a = d->getOperand(0);
        }
        return LoopPaths::memory;
    }
    if (isa<cir::LoadOp, cir::AtomicFenceOp>(op)) return LoopPaths::nothing;
    if (auto a = dyn_cast<cir::InlineAsmOp>(op); a && onlyNonBlockingInstructions(a.getAsmString()))
        return LoopPaths::nothing;
    const OpReading r = readingOf(op->getName().getStringRef()).reading;
    if (r == OpReading::Value || r == OpReading::Float) return LoopPaths::nothing;
    if (r == OpReading::Atomic) return LoopPaths::atomics;
    if (r != OpReading::Plain) {
        if (isa<cir::LLVMIntrinsicCallOp>(op) && !mayBlock(op)) return LoopPaths::nothing;
        return LoopPaths::memory | LoopPaths::atomics;
    }
    // Control, the marks of a variable's life, and what writes only what it
    // is handed.
    if (op->getNumRegions() || op->hasTrait<OpTrait::IsTerminator>() ||
        isa<cir::AllocaOp, cir::LifetimeStartOp, cir::LifetimeEndOp, cir::PrefetchOp, cir::StackSaveOp,
            cir::StackRestoreOp>(op))
        return LoopPaths::nothing;
    return LoopPaths::memory;
}

class Reader {
public:
    explicit Reader(LoopPaths &facts) : facts(facts) {}

    PathVerdict loop(Operation *l) {
        auto iface = cast<cir::LoopOpInterface>(l);
        head = l;
        auto once = [&](State s) {
            std::vector<State> out;
            if (isa<cir::DoWhileOp>(l)) {
                out = body(iface.getBody(), std::move(s));
                out = condition(iface.getCond(), std::move(out));
            } else {
                std::vector<State> in;
                in.push_back(std::move(s));
                out = condition(iface.getCond(), std::move(in));
                out = each(std::move(out), [&](State t) { return body(iface.getBody(), std::move(t)); });
                if (auto f = dyn_cast<cir::ForOp>(l))
                    out = each(std::move(out), [&](State t) { return region(f.getStep(), std::move(t)); });
            }
            for (State &t : out)
                if (t.how == How::Go) t.how = How::Round;
            return out;
        };
        return judge(once);
    }

    PathVerdict recursion(cir::FuncOp f) {
        self = f;
        Block &entry = f.getBody().front();
        auto once = [&](State s) {
            llvm::SmallVector<Sym, 4> args = s.next;
            s.next.clear();
            for (auto [i, a] : llvm::enumerate(entry.getArguments()))
                s.vals[a] = args.size() == entry.getNumArguments() ? args[i] : leaf(a.getAsOpaquePointer());
            enterFunction(f, s);
            return region(f.getBody(), std::move(s));
        };
        return judge(once);
    }

private:
    LoopPaths &facts;
    std::map<Expr, Sym> ids;
    std::vector<Expr> exprs{Expr{Expr::Fresh, nullptr, ~0ull, {}}};
    uint64_t counter = 0;
    size_t steps = 0;
    bool gaveUp = false;
    Operation *head = nullptr;
    cir::FuncOp self;
    llvm::SmallVector<Operation *, 4> stack;  // the functions entered

    // ---- Expressions.

    Sym intern(Expr e) {
        auto [it, fresh] = ids.try_emplace(e, exprs.size());
        if (fresh) exprs.push_back(std::move(e));
        return it->second;
    }
    Sym fresh() { return intern(Expr{Expr::Fresh, nullptr, ++counter, {}}); }
    Sym leaf(const void *key) { return intern(Expr{Expr::Leaf, key, 0, {}}); }
    Sym constant(Attribute a) { return intern(Expr{Expr::Constant, a.getAsOpaquePointer(), 0, {}}); }
    const Expr &at(Sym s) const { return exprs[s]; }

    std::optional<bool> asBool(Sym s) const {
        if (at(s).kind != Expr::Constant) return std::nullopt;
        auto a = Attribute::getFromOpaquePointer(at(s).key);
        if (auto b = dyn_cast<cir::BoolAttr>(a)) return b.getValue();
        if (auto i = dyn_cast<cir::IntAttr>(a)) return !i.getValue().isZero();
        if (auto p = dyn_cast<cir::ConstPtrAttr>(a)) return !p.isNullValue();
        return std::nullopt;
    }
    std::optional<int64_t> asInt(Sym s) const {
        if (at(s).kind != Expr::Constant) return std::nullopt;
        auto i = dyn_cast<cir::IntAttr>(Attribute::getFromOpaquePointer(at(s).key));
        if (!i || i.getValue().getSignificantBits() > 63) return std::nullopt;
        return cast<cir::IntType>(i.getType()).isSigned() ? i.getSInt() : static_cast<int64_t>(i.getUInt());
    }
    Operation *opOf(Sym s) const {
        return at(s).kind == Expr::Pure ? static_cast<Operation *>(const_cast<void *>(at(s).key)) : nullptr;
    }

    // Two operations compute the same of the same operands.
    std::map<std::string, Operation *> samples;
    llvm::DenseMap<Operation *, Operation *> sampleOf;
    Sym pure(Operation *op, llvm::ArrayRef<Sym> args) {
        Operation *&sample = sampleOf[op];
        if (!sample) {
            std::string k;
            llvm::raw_string_ostream os(k);
            os << op->getName();
            op->getAttrDictionary().print(os);
            for (Type t : op->getResultTypes()) os << ' ' << t.getAsOpaquePointer();
            for (Type t : op->getOperandTypes()) os << ' ' << t.getAsOpaquePointer();
            sample = samples.try_emplace(k, op).first->second;
        }
        return intern(Expr{Expr::Pure, sample, 0, llvm::SmallVector<Sym, 2>(args.begin(), args.end())});
    }

    // An address without the steps that leave it where it is: the first
    // member of a record is where the record is.
    Sym place(Sym a) const {
        while (at(a).kind == Expr::Member && at(a).n == 0) a = at(a).args[0];
        return a;
    }

    // The same expression, but for the values it read from memory at
    // different times: if two such differ, a location changed. Both must
    // read the same locations.
    bool sameButForReads(Sym a, Sym b, const State &s) const {
        if (a == b) return true;
        const Expr &x = at(a), &y = at(b);
        if (x.kind != y.kind) return false;
        if (x.kind == Expr::Read) return place(x.args[0]) == place(y.args[0]) && current(a, s) && current(b, s);
        if (x.kind != Expr::Pure || x.key != y.key || x.args.size() != y.args.size()) return false;
        llvm::DenseSet<std::pair<Sym, Sym>> seen;
        return sameButForReads(a, b, s, seen);
    }
    bool sameButForReads(Sym a, Sym b, const State &s, llvm::DenseSet<std::pair<Sym, Sym>> &seen) const {
        if (a == b || !seen.insert({a, b}).second) return true;
        const Expr &x = at(a), &y = at(b);
        if (x.kind != Expr::Pure || y.kind != Expr::Pure) return sameButForReads(a, b, s);
        if (x.key != y.key || x.args.size() != y.args.size()) return false;
        return llvm::all_of(llvm::zip(x.args, y.args), [&](auto p) {
            return sameButForReads(std::get<0>(p), std::get<1>(p), s, seen);
        });
    }
    // A value read in this iteration or the last, at a location this
    // thread has not written since.
    static bool current(Sym v, const State &s) {
        return llvm::any_of(s.seen, [&](const Seen &r) { return r.value == v; });
    }

    // Whether an expression is computed from another.
    bool contains(Sym in, Sym what) const {
        return anyWithin(in, [&](Sym a) { return a == what; });
    }
    // Whether an expression, or a part of it, is such: each part once.
    bool anyWithin(Sym in, llvm::function_ref<bool(Sym)> is) const {
        llvm::SmallVector<Sym, 8> work{in};
        llvm::DenseSet<Sym> seen;
        while (!work.empty()) {
            const Sym s = work.pop_back_val();
            if (!seen.insert(s).second) continue;
            if (is(s)) return true;
            work.append(at(s).args.begin(), at(s).args.end());
        }
        return false;
    }
    // Whether a mask takes marks off a pointer, rather than the pointer off
    // its marks.
    bool keepsHighBits(Sym mask) const {
        if (at(mask).kind != Expr::Constant) return false;
        auto i = dyn_cast<cir::IntAttr>(Attribute::getFromOpaquePointer(at(mask).key));
        return i && i.getValue().isNegative();
    }
    // Under what a value's bits are the value read: a cast, and a mask by a
    // constant (a marked pointer's mark taken off).
    Sym underMask(Sym v) const {
        for (;;) {
            Operation *op = opOf(v);
            if (isa_and_nonnull<cir::CastOp>(op)) {
                v = at(v).args[0];
                continue;
            }
            if (isa_and_nonnull<cir::AndOp>(op)) {
                if (keepsHighBits(at(v).args[1])) v = at(v).args[0];
                else if (keepsHighBits(at(v).args[0])) v = at(v).args[1];
                else return v;
                continue;
            }
            return v;
        }
    }
    // The address a value was loaded from: kNone when it was not.
    Sym loadedFrom(Sym v) const {
        v = underMask(v);
        return at(v).kind == Expr::Read || at(v).kind == Expr::Start ? at(v).args[0] : kNone;
    }

    // ---- Memory.

    // The variable or object an address is in.
    Sym rootOf(Sym a) const {
        while (at(a).kind == Expr::Member || at(a).kind == Expr::Element) a = at(a).args[0];
        return a;
    }
    // Whether an address is in one of the variables of the functions being
    // followed. One whose address went elsewhere is written only by what
    // clobbers it below.
    bool local(Sym a) const { return own(rootOf(a)); }
    bool own(Sym root) const {
        if (at(root).kind != Expr::Slot) return false;
        auto slot = Value::getFromOpaquePointer(at(root).key).getDefiningOp<cir::AllocaOp>();
        return slot && !facts.escapes(slot);
    }

    // Whether an address lies on the way to another: one object holds the
    // other.
    bool within(Sym inner, Sym outer) const {
        for (Sym a = inner;; a = at(a).args[0]) {
            if (a == outer) return true;
            if (at(a).kind != Expr::Member && at(a).kind != Expr::Element) return false;
        }
    }
    bool mayOverlap(Sym a, Sym b) const {
        if (a == b) return true;
        const Sym ra = rootOf(a), rb = rootOf(b);
        if (ra != rb) {
            // Two variables, two globals, a variable and anything reached
            // from outside: apart. A pointer may lead to any but a variable
            // whose address it cannot have.
            if (own(ra) || own(rb)) return false;
            const bool na = isGlobal(ra) || at(ra).kind == Expr::Slot, nb = isGlobal(rb) || at(rb).kind == Expr::Slot;
            return !(na && nb);
        }
        if (within(a, b) || within(b, a)) return true;
        // The steps down from the common root: apart where they first differ
        // by a member, or by two constant elements.
        llvm::SmallVector<Sym, 6> pa, pb;
        for (Sym x = a; x != ra; x = at(x).args[0]) pa.push_back(x);
        for (Sym x = b; x != rb; x = at(x).args[0]) pb.push_back(x);
        std::reverse(pa.begin(), pa.end());
        std::reverse(pb.begin(), pb.end());
        for (auto [x, y] : llvm::zip(pa, pb)) {
            if (x == y) continue;
            if (at(x).kind == Expr::Member && at(y).kind == Expr::Member) return at(x).n == at(y).n;
            if (at(x).kind == Expr::Element && at(y).kind == Expr::Element) {
                auto i = asInt(at(x).args[1]), j = asInt(at(y).args[1]);
                return !(i && j && *i != *j);
            }
            return true;
        }
        return true;
    }
    bool isGlobal(Sym a) const {
        return at(a).kind == Expr::Leaf && at(a).n == 1;
    }

    ModuleOp module() { return (head ? head : self.getOperation())->getParentOfType<ModuleOp>(); }

    // What a constant global holds (a static constexpr member, which the
    // front end reads from memory): the same for good.
    Sym constantGlobal(Sym addr) {
        if (!isGlobal(addr)) return kNone;
        auto [it, fresh] = constants.try_emplace(addr, kNone);
        if (!fresh) return it->second;
        auto name = cast<StringAttr>(Attribute::getFromOpaquePointer(at(addr).key));
        auto g = module() ? module().lookupSymbol<cir::GlobalOp>(name) : cir::GlobalOp();
        if (!g || !g.getConstant() || cir::isInterposableLinkage(g.getLinkage())) return kNone;
        auto init = g.getInitialValue();
        if (!init || !isa<cir::IntAttr, cir::BoolAttr>(*init)) return kNone;
        const Sym k = constant(*init);
        return constants[addr] = k;
    }
    llvm::DenseMap<Sym, Sym> constants;

    Sym load(State &s, Sym addr) {
        if (const Sym k = constantGlobal(addr); k != kNone) return k;
        if (auto it = s.mem.find(addr); it != s.mem.end()) return it->second;
        // Part of an object whose contents are known as a whole.
        for (Sym a = addr; at(a).kind == Expr::Member || at(a).kind == Expr::Element;) {
            a = at(a).args[0];
            if (auto it = s.mem.find(a); it != s.mem.end())
                return intern(Expr{Expr::Pure, nullptr, addr, {it->second}});
        }
        // The whole of one known in part, or one never written here.
        for (auto &[a, v] : s.mem)
            if (a != addr && within(a, addr)) return fresh();
        const uint64_t since = local(addr) ? 0 : s.clobbers;
        return intern(Expr{Expr::Start, nullptr, since, {addr}});
    }
    void store(State &s, Sym addr, Sym v) {
        llvm::erase_if(s.seen, [&](const Seen &r) { return place(r.location) == place(addr) && r.value != v; });
        forget(s, addr);
        s.mem[addr] = v;
    }
    // What was known of memory that may overlap an address goes; memory
    // reached by a pointer may be anything else reached by one.
    void forget(State &s, Sym addr) {
        for (auto it = s.mem.begin(); it != s.mem.end();) {
            if (it->first != addr && mayOverlap(it->first, addr)) it = s.mem.erase(it);
            else ++it;
        }
        // A value loaded later from elsewhere may be this one.
        if (!local(addr)) ++s.clobbers;
    }
    void havoc(State &s, Sym addr) {
        const Sym root = rootOf(addr);
        for (auto it = s.mem.begin(); it != s.mem.end();) {
            if (rootOf(it->first) == root) it = s.mem.erase(it);
            else ++it;
        }
        if (at(root).kind == Expr::Slot) s.mem[root] = fresh();
        if (!own(root)) havocAll(s);
    }
    void havocAll(State &s) {
        ++s.clobbers;
        for (auto it = s.mem.begin(); it != s.mem.end();) {
            if (!local(it->first)) it = s.mem.erase(it);
            else ++it;
        }
    }
    // This thread wrote v to an atomic location, or may have (kNone: a
    // value nothing is known of): what was read there is no longer what a
    // change by another thread is told from, unless it is what was written.
    void wrote(State &s, Sym location, Sym v) {
        llvm::erase_if(s.seen, [&](const Seen &r) { return mayOverlap(r.location, location) && r.value != v; });
        s.mem.erase(location);
        if (!local(location)) ++s.clobbers;
    }
    Sym read(State &s, Sym location) {
        const Sym v = intern(Expr{Expr::Read, nullptr, ++counter, {location}});
        s.seen.push_back({location, v, true});
        return v;
    }

    // ---- What a condition says.

    // Takes a condition as given; false when that contradicts what is
    // known on this path.
    bool assume(State &s, Sym c, bool holds) {
        if (auto k = asBool(c)) return *k == holds;
        for (const Guard &g : s.guards)
            if (g.cond == c) return g.holds == holds;
        s.guards.push_back({c, holds});
        Operation *op = opOf(c);
        if (!op) return true;
        const Expr e = at(c);
        if (isa<cir::NotOp>(op)) return assume(s, e.args[0], !holds);
        if (auto k = dyn_cast<cir::CastOp>(op)) {
            switch (k.getKind()) {
            case cir::CastKind::int_to_bool:
            case cir::CastKind::ptr_to_bool:
            case cir::CastKind::bool_to_int:
            case cir::CastKind::integral:
                return assume(s, e.args[0], holds);
            default:
                return true;
            }
        }
        if (isa<cir::AndOp>(op) && isa<cir::BoolType>(op->getResult(0).getType()) && holds)
            return assume(s, e.args[0], true) && assume(s, e.args[1], true);
        if (isa<cir::OrOp>(op) && isa<cir::BoolType>(op->getResult(0).getType()) && !holds)
            return assume(s, e.args[0], false) && assume(s, e.args[1], false);
        if (auto cmp = dyn_cast<cir::CmpOp>(op)) {
            const bool eq = cmp.getKind() == cir::CmpOpKind::eq, ne = cmp.getKind() == cir::CmpOpKind::ne;
            if (!eq && !ne) return true;
            const Sym a = e.args[0], b = e.args[1];
            const bool equal = eq == holds;
            if (a == b) return equal;
            // Two reads of one location that differ: it changed between.
            if (!equal && sameButForReads(a, b, s)) {
                bool now = false;
                for (const Seen &r : s.seen) now |= r.thisTime && (contains(a, r.value) || contains(b, r.value));
                if (now) s.changed = true;
            }
            // Against a zero or a null, the value itself.
            if (auto z = asBool(b); z && !*z) return assume(s, a, !equal);
            if (auto z = asBool(a); z && !*z) return assume(s, b, !equal);
        }
        return true;
    }

    // ---- Following the code.

    using Step = llvm::function_ref<std::vector<State>(State)>;
    std::vector<State> each(std::vector<State> in, Step f) {
        std::vector<State> out;
        for (State &s : in) {
            if (s.how != How::Go) {
                out.push_back(std::move(s));
                continue;
            }
            for (State &t : f(std::move(s))) out.push_back(std::move(t));
            if (out.size() > kMaxPaths) gaveUp = true;
            if (gaveUp) return {};
        }
        return out;
    }

    // What was found on the ways the loop is left: a condition found the
    // other way on a way round is one the loop goes round for.
    llvm::DenseSet<std::pair<Sym, unsigned>> left;
    void leaves(const State &s) {
        for (const Guard &g : s.guards) left.insert({g.cond, g.holds});
    }

    std::vector<State> body(Region &r, State s) {
        std::vector<State> out = region(r, std::move(s));
        for (State &t : out)
            if (t.how == How::Continue) t.how = How::Go;
            else if (t.how == How::Break) t.how = How::Leave;
        return out;
    }
    std::vector<State> condition(Region &r, std::vector<State> in) {
        std::vector<State> out = each(std::move(in), [&](State s) { return region(r, std::move(s)); });
        std::vector<State> on;
        for (State &s : out) {
            if (s.how != How::Go) {
                on.push_back(std::move(s));
                continue;
            }
            if (s.yielded.size() != 1) {
                gaveUp = true;
                return {};
            }
            State out = s;
            if (assume(out, out.yielded[0], false)) leaves(out);
            if (assume(s, s.yielded[0], true)) {
                s.yielded.clear();
                on.push_back(std::move(s));
            }
        }
        return on;
    }

    std::vector<State> region(Region &r, State s) {
        std::vector<State> out;
        s.yielded.clear();
        if (r.empty()) {
            out.push_back(std::move(s));
            return out;
        }
        // Blocks after the first are reached only by a branch; with one,
        // the control flow is not the regions'.
        Operation *term = r.front().empty() ? nullptr : &r.front().back();
        if (term && term->getNumSuccessors()) {
            gaveUp = true;
            return out;
        }
        out.push_back(std::move(s));
        for (Operation &op : r.front()) {
            if (llvm::none_of(out, [](const State &t) { return t.how == How::Go; })) break;
            out = each(std::move(out), [&](State t) { return step(&op, std::move(t)); });
            if (gaveUp) return {};
        }
        return out;
    }

    static std::vector<State> one(State s) {
        std::vector<State> v;
        v.push_back(std::move(s));
        return v;
    }

    Sym val(State &s, Value v) {
        const Sym x = valueOf(s, v);
        if (isa<cir::IntType>(v.getType())) types.try_emplace(x, v.getType());
        return x;
    }
    llvm::DenseMap<Sym, Type> types;  // of the integers met
    Sym valueOf(State &s, Value v) {
        if (auto it = s.vals.find(v); it != s.vals.end()) return it->second;
        // A variable of the function declared before the loop, a global, or
        // a value computed before it.
        Operation *def = v.getDefiningOp();
        if (isa_and_nonnull<cir::AllocaOp>(def)) return intern(Expr{Expr::Slot, v.getAsOpaquePointer(), 0, {}});
        if (def && def->hasTrait<OpTrait::ConstantLike>())
            if (auto k = dyn_cast<cir::ConstantOp>(def)) return constant(k.getValue());
        if (auto gg = dyn_cast_or_null<cir::GetGlobalOp>(def)) return global(gg);
        if (def && address(def)) return s.vals[v] = addressOf(s, def);
        return leaf(v.getAsOpaquePointer());
    }
    Sym global(cir::GetGlobalOp gg) {
        return intern(Expr{Expr::Leaf, StringAttr::get(gg.getContext(), gg.getName()).getAsOpaquePointer(), 1, {}});
    }
    static bool address(Operation *op) {
        if (isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp, cir::BaseClassAddrOp>(op)) return true;
        auto c = dyn_cast<cir::CastOp>(op);
        return c && isa<cir::PointerType>(c.getType()) && isa<cir::PointerType>(c.getSrc().getType());
    }
    Sym addressOf(State &s, Operation *op) {
        if (auto m = dyn_cast<cir::GetMemberOp>(op))
            return intern(Expr{Expr::Member, m.getAddrTy().getPointee().getAsOpaquePointer(), m.getIndex(),
                               {val(s, m.getAddr())}});
        if (auto e = dyn_cast<cir::GetElementOp>(op))
            return intern(Expr{Expr::Element, nullptr, 0, {val(s, e.getBase()), val(s, e.getIndex())}});
        if (auto p = dyn_cast<cir::PtrStrideOp>(op))
            return intern(Expr{Expr::Element, nullptr, 1, {val(s, p.getBase()), val(s, p.getStride())}});
        if (auto b = dyn_cast<cir::BaseClassAddrOp>(op)) {
            const uint64_t off = b.getOffset().getZExtValue();
            const Sym d = val(s, b.getDerivedAddr());
            return off ? intern(Expr{Expr::Member, nullptr, (1ull << 32) + off, {d}}) : d;
        }
        return val(s, op->getOperand(0));
    }

    std::vector<State> step(Operation *op, State s) {
        if (++steps > kMaxSteps) gaveUp = true;
        if (gaveUp) return {};
        auto set = [&](unsigned i, Sym v) { s.vals[op->getResult(i)] = v; };

        // Where control goes.
        if (auto y = dyn_cast<cir::YieldOp>(op)) {
            llvm::SmallVector<Sym, 1> v;
            for (Value x : y.getOperands()) v.push_back(val(s, x));
            s.yielded = v;
            return one(std::move(s));
        }
        if (auto c = dyn_cast<cir::ConditionOp>(op)) {
            const Sym v = val(s, c.getCondition());
            s.yielded.assign(1, v);
            return one(std::move(s));
        }
        if (isa<cir::BreakOp>(op)) return s.how = How::Break, one(std::move(s));
        if (isa<cir::ContinueOp>(op)) return s.how = How::Continue, one(std::move(s));
        if (isa<cir::UnreachableOp, cir::TrapOp, cir::ThrowOp>(op)) return s.how = How::Leave, one(std::move(s));
        if (auto r = dyn_cast<cir::ReturnOp>(op)) {
            llvm::SmallVector<Sym, 1> v;
            for (Value x : r.getOperands()) v.push_back(val(s, x));
            s.yielded = v;
            return s.how = How::Leave, one(std::move(s));
        }
        if (isa<cir::GotoOp, cir::LabelOp, cir::IndirectGotoOp, cir::IndirectBrOp, cir::TryCallOp>(op)) {
            gaveUp = true;
            return {};
        }

        // Regions.
        if (auto i = dyn_cast<cir::IfOp>(op)) {
            const Sym c = val(s, i.getCondition());
            return branch(c, i.getThenRegion(), i.getElseRegion(), nullptr, std::move(s));
        }
        if (auto t = dyn_cast<cir::TernaryOp>(op)) {
            const Sym c = val(s, t.getCond());
            return branch(c, t.getTrueRegion(), t.getFalseRegion(), t->getNumResults() ? op : nullptr, std::move(s));
        }
        if (auto sc = dyn_cast<cir::ScopeOp>(op)) {
            std::vector<State> out = region(op->getRegion(0), std::move(s));
            results(op, out);
            return out;
        }
        if (isa<cir::CleanupScopeOp>(op)) {
            // The cleanup runs however the body is left.
            std::vector<State> out;
            for (State &t : region(op->getRegion(0), std::move(s))) {
                const How how = t.how;
                const auto yielded = t.yielded;
                t.how = How::Go;
                if (op->getRegion(1).empty()) {
                    t.how = how;
                    out.push_back(std::move(t));
                    continue;
                }
                for (State &u : region(op->getRegion(1), std::move(t))) {
                    if (u.how == How::Go) u.how = how;
                    u.yielded = yielded;
                    out.push_back(std::move(u));
                }
            }
            return out;
        }
        if (isa<cir::TryOp>(op)) {
            // Through the body, or into a handler from anywhere in it.
            State caught = s;
            found(s, caught);
            op->getRegion(0).walk([&](Operation *o) { clobberedBy(o, caught); });
            std::vector<State> out = region(op->getRegion(0), std::move(s));
            for (Region &handler : op->getRegions().drop_front())
                for (State &t : region(handler, caught)) out.push_back(std::move(t));
            return out;
        }
        if (auto sw = dyn_cast<cir::SwitchOp>(op)) return switchOn(sw, std::move(s));
        if (isa<cir::LoopOpInterface>(op)) return inner(op, std::move(s));

        // Memory.
        if (auto a = dyn_cast<cir::AllocaOp>(op)) {
            const Sym slot = intern(Expr{Expr::Slot, a.getResult().getAsOpaquePointer(), 0, {}});
            set(0, slot);
            return one(std::move(s));
        }
        if (auto ld = dyn_cast<cir::LoadOp>(op)) {
            const Sym a = val(s, ld.getAddr());
            if (ld.getMemOrder() || ld.getIsVolatile()) {
                s.lastAtomic = op;
                const Sym v = read(s, a);
                set(0, v);
            } else {
                const Sym v = load(s, a);
                set(0, v);
            }
            return one(std::move(s));
        }
        if (auto st = dyn_cast<cir::StoreOp>(op)) {
            const Sym a = val(s, st.getAddr()), v = val(s, st.getValue());
            if (st.getMemOrder() || st.getIsVolatile()) wrote(s, a, v);
            else store(s, a, v);
            return one(std::move(s));
        }
        if (auto c = dyn_cast<cir::CopyOp>(op)) {
            const Sym d = val(s, c.getDst()), v = load(s, val(s, c.getSrc()));
            store(s, d, v);
            return one(std::move(s));
        }
        if (auto c = dyn_cast<cir::AtomicCmpXchgOp>(op)) {
            const Sym l = val(s, c.getPtr()), e = val(s, c.getExpected()), d = val(s, c.getDesired());
            State won = s;
            s.lastAtomic = won.lastAtomic = op;
            cas(s, won, l, e, d);
            s.vals[c.getOld()] = read(s, l);
            s.vals[c.getSuccess()] = truth(c, false);
            won.vals[c.getOld()] = e;
            won.vals[c.getSuccess()] = truth(c, true);
            return two(std::move(s), std::move(won));
        }
        if (isa<cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicTestAndSetOp, cir::AtomicClearOp>(op)) {
            s.lastAtomic = op;
            const Sym l = val(s, op->getOperand(0));
            wrote(s, l, kNone);
            for (Value r : op->getResults()) s.vals[r] = fresh();
            return one(std::move(s));
        }
        if (auto call = dyn_cast<cir::CallOp>(op)) return callTo(call, std::move(s));

        // Values.
        if (auto k = dyn_cast<cir::ConstantOp>(op)) {
            set(0, constant(k.getValue()));
            return one(std::move(s));
        }
        if (auto gg = dyn_cast<cir::GetGlobalOp>(op)) {
            set(0, global(gg));
            return one(std::move(s));
        }
        if (address(op)) {
            const Sym a = addressOf(s, op);
            set(0, a);
            return one(std::move(s));
        }
        if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::PrefetchOp, cir::AtomicFenceOp, cir::AssumeOp>(op))
            return one(std::move(s));
        const OpReading r = readingOf(op->getName().getStringRef()).reading;
        if (r == OpReading::Value || r == OpReading::Float) {
            llvm::SmallVector<Sym, 4> args;
            for (Value x : op->getOperands()) args.push_back(val(s, x));
            const Sym v = pure(op, args);
            for (auto [i, r] : llvm::enumerate(op->getResults()))
                s.vals[r] = op->getNumResults() == 1 ? v : intern(Expr{Expr::Pure, nullptr, i, {v}});
            return one(std::move(s));
        }
        // Anything else: its results are not known, and it may write what it
        // is handed.
        clobberedBy(op, s);
        return one(std::move(s));
    }

    void results(Operation *op, std::vector<State> &out) {
        for (State &t : out)
            if (t.how == How::Go)
                for (auto [i, r] : llvm::enumerate(op->getResults()))
                    t.vals[r] = i < t.yielded.size() ? t.yielded[i] : fresh();
    }

    Sym truth(Operation *op, bool b) { return constant(cir::BoolAttr::get(op->getContext(), b)); }

    static std::vector<State> two(State a, State b) {
        std::vector<State> v;
        v.push_back(std::move(a));
        v.push_back(std::move(b));
        return v;
    }

    // Two ways on that no condition of the code tells apart: one nothing is
    // known of, false on the first and true on the second.
    void found(State &no, State &yes) {
        const Sym which = fresh();
        no.guards.push_back({which, false});
        yes.guards.push_back({which, true});
    }

    // A compare-and-swap of location l from e to d: `lost` where it fails,
    // `won` where it succeeds.
    void cas(State &lost, State &won, Sym l, Sym e, Sym d) {
        found(lost, won);
        for (const Seen &r : lost.seen)
            if (r.value == e && place(r.location) == place(l)) {
                lost.changed = true;
                lost.moves.push_back({l, e, d});
                won.moves.push_back({l, e, d});
                break;
            }
        wrote(won, l, d);
    }

    std::vector<State> branch(Sym c, Region &yes, Region &no, Operation *result, State s) {
        std::vector<State> out;
        State other = s;
        if (assume(s, c, true))
            for (State &t : region(yes, std::move(s))) out.push_back(std::move(t));
        if (gaveUp) return {};
        if (assume(other, c, false))
            for (State &t : region(no, std::move(other))) out.push_back(std::move(t));
        if (result) results(result, out);
        return out;
    }

    std::vector<State> switchOn(cir::SwitchOp sw, State s) {
        const Sym c = val(s, sw.getCondition());
        llvm::SmallVector<cir::CaseOp, 8> cases;
        Region &r = sw->getRegion(0);
        if (r.empty()) return one(std::move(s));
        for (Operation &o : r.front()) {
            if (auto k = dyn_cast<cir::CaseOp>(&o)) cases.push_back(k);
            else if (!isa<cir::YieldOp>(&o)) {
                gaveUp = true;  // code of the switch outside its cases
                return {};
            }
        }
        std::vector<State> out;
        bool hasDefault = false;
        // Which case is taken, as conditions on what is switched on; none of
        // them when none is.
        auto taken = [&](State &t, size_t k) {
            if (at(c).kind == Expr::Constant) return;
            for (size_t j = 0; j < cases.size(); ++j)
                if (cases[j].getKind() != cir::CaseOpKind::Default)
                    t.guards.push_back({intern(Expr{Expr::Pure, nullptr, (1ull << 40) + j, {c}}), j == k});
        };
        // Enters at one case, and falls through to the next until a break.
        auto from = [&](size_t i, State t) {
            taken(t, i);
            std::vector<State> now = one(std::move(t));
            for (; i < cases.size(); ++i)
                now = each(std::move(now), [&](State u) { return region(cases[i]->getRegion(0), std::move(u)); });
            for (State &u : now) {
                if (u.how == How::Break) u.how = How::Go;
                out.push_back(std::move(u));
            }
        };
        for (size_t i = 0; i < cases.size() && !gaveUp; ++i) {
            if (cases[i].getKind() == cir::CaseOpKind::Default) {
                hasDefault = true;
                from(i, s);
                continue;
            }
            // A constant condition takes its own case.
            if (at(c).kind == Expr::Constant && cases[i].getKind() == cir::CaseOpKind::Equal) {
                auto want = dyn_cast<cir::IntAttr>(cases[i].getValue()[0]);
                auto have = dyn_cast<cir::IntAttr>(Attribute::getFromOpaquePointer(at(c).key));
                if (want && have && want.getValue() == have.getValue()) {
                    out.clear();
                    from(i, s);
                    return out;
                }
                if (want && have) continue;
            }
            from(i, s);
        }
        if (!hasDefault) {
            taken(s, cases.size());
            out.push_back(std::move(s));
        }
        if (gaveUp) return {};
        return out;
    }

    // A loop inside: what it writes is not known after it. Whether it
    // waits is asked of it by itself.
    std::vector<State> inner(Operation *l, State s) {
        // A recursion made in a loop is not followed, nor a jump.
        bool lost = false;
        cir::ReturnOp ret;
        l->walk([&](Operation *o) {
            if (auto c = dyn_cast<cir::CallOp>(o); c && self && lookupCallee(c) == self) lost = true;
            if (isa<cir::GotoOp, cir::LabelOp, cir::IndirectGotoOp, cir::IndirectBrOp>(o)) lost = true;
            if (auto r = dyn_cast<cir::ReturnOp>(o)) ret = r;
            clobberedBy(o, s);
        });
        if (lost) {
            gaveUp = true;
            return {};
        }
        if (!ret) return one(std::move(s));
        // It may return from inside, with a value nothing is known of: the
        // way the function is left even when the loop itself never ends.
        State back = s;
        found(s, back);
        back.how = How::Leave;
        back.yielded.clear();
        for (unsigned i = 0; i < ret->getNumOperands(); ++i) back.yielded.push_back(fresh());
        return two(std::move(s), std::move(back));
    }

    // What an operation not followed may write: the object of a store, and
    // of each address it is handed.
    void clobberedBy(Operation *o, State &s) {
        if (auto st = dyn_cast<cir::StoreOp>(o)) {
            const Sym a = placeOutside(s, st.getAddr());
            if (st.getMemOrder() || st.getIsVolatile()) wroteUnknown(s, a);
            else havoc(s, a);
            return;
        }
        if (o->getNumRegions()) return;
        for (Value r : o->getResults()) s.vals[r] = fresh();
        auto call = dyn_cast<cir::CallOp>(o);
        if (!call && writesOfOp(o) == LoopPaths::nothing) return;
        const unsigned w = call ? facts.writesOf(lookupCallee(call)) : writesOfOp(o);
        if (w == LoopPaths::nothing) return;
        for (Value v : o->getOperands())
            if (isa<cir::PointerType>(v.getType())) havoc(s, placeOutside(s, v));
        if (w & LoopPaths::memory) havocAll(s);
        if (w & LoopPaths::atomics) s.seen.clear();
    }
    void wroteUnknown(State &s, Sym a) {
        wrote(s, a, kNone);
        if (at(a).kind == Expr::Fresh) s.seen.clear();
    }
    // An address named inside code not followed: found by its steps when it
    // starts at a variable or a global, else any.
    Sym placeOutside(State &s, Value v) {
        if (auto it = s.vals.find(v); it != s.vals.end()) return it->second;
        Operation *def = v.getDefiningOp();
        if (isa_and_nonnull<cir::AllocaOp>(def)) return intern(Expr{Expr::Slot, v.getAsOpaquePointer(), 0, {}});
        if (auto gg = dyn_cast_or_null<cir::GetGlobalOp>(def)) return global(gg);
        if (def && address(def)) return placeOutside(s, def->getOperand(0));
        return fresh();
    }

    void enterFunction(cir::FuncOp f, State &s) {
        // Its variables start unset, whatever an earlier call left.
        f.walk([&](cir::AllocaOp a) {
            const Sym slot = intern(Expr{Expr::Slot, a.getResult().getAsOpaquePointer(), 0, {}});
            for (auto it = s.mem.begin(); it != s.mem.end();)
                if (rootOf(it->first) == slot) it = s.mem.erase(it);
                else ++it;
        });
    }

    std::vector<State> callTo(cir::CallOp call, State s) {
        const AtomicCall a = atomicCall(call);
        if (a) {
            s.lastAtomic = call;
            const Sym l = val(s, call.getOperand(a.object));
            const bool sret = a.object == 1;
            auto answer = [&](State &t, Sym v) {
                if (sret) store(t, val(t, call.getOperand(0)), v);
                else if (call->getNumResults()) t.vals[call->getResult(0)] = v;
            };
            switch (a.kind) {
            case AtomicCall::Load:
                answer(s, read(s, l));
                return one(std::move(s));
            case AtomicCall::Store: {
                const bool hasValue = call.getNumOperands() > a.object + 1;
                const Sym v = hasValue ? val(s, call.getOperand(a.object + 1)) : kNone;
                wrote(s, l, v);
                answer(s, v == kNone ? fresh() : v);
                return one(std::move(s));
            }
            case AtomicCall::Rmw:
                wrote(s, l, kNone);
                answer(s, fresh());
                return one(std::move(s));
            case AtomicCall::Cas: {
                const Sym slot = val(s, call.getOperand(a.expected));
                const Sym e = load(s, slot), d = val(s, call.getOperand(a.expected + 1));
                State won = s;
                cas(s, won, l, e, d);
                store(s, slot, read(s, l));
                answer(s, truth(call, false));
                answer(won, truth(call, true));
                return two(std::move(s), std::move(won));
            }
            case AtomicCall::None: break;
            }
        }
        cir::FuncOp f = lookupCallee(call);
        if (f && self && f == self && stack.empty()) {
            for (Value v : call.getOperands()) s.next.push_back(val(s, v));
            s.how = How::Round;
            // What follows the call runs after the next time round; other
            // calls there are other ways round.
            State after = s;
            after.how = How::Go;
            after.next.clear();
            havocAll(after);
            after.seen.clear();
            for (Value v : call.getOperands())
                if (isa<cir::PointerType>(v.getType())) havoc(after, val(after, v));
            for (Value r : call->getResults()) after.vals[r] = fresh();
            return two(std::move(s), std::move(after));
        }
        if (f && !f.getBody().empty() && !cir::isInterposableLinkage(f.getLinkage()) && stack.size() < kMaxDepth &&
            f != self && !llvm::is_contained(stack, f.getOperation()) &&
            (!head || head->getParentOfType<cir::FuncOp>() != f)) {
            Block &entry = f.getBody().front();
            if (entry.getNumArguments() == call.getNumOperands()) {
                for (auto [p, v] : llvm::zip(entry.getArguments(), call.getOperands())) {
                    const Sym x = val(s, v);
                    s.vals[p] = x;
                }
                enterFunction(f, s);
                stack.push_back(f);
                std::vector<State> out = region(f.getBody(), std::move(s));
                stack.pop_back();
                std::vector<State> on;
                for (State &t : out) {
                    // A return comes back here; an abort does not.
                    if (t.how == How::Leave && !returned(t, f)) {
                        on.push_back(std::move(t));
                        continue;
                    }
                    t.how = How::Go;
                    for (auto [i, r] : llvm::enumerate(call->getResults()))
                        t.vals[r] = i < t.yielded.size() ? t.yielded[i] : fresh();
                    t.yielded.clear();
                    on.push_back(std::move(t));
                }
                return on;
            }
        }
        // Not followed.
        if (touchesOnlyItsArguments(f)) {
            for (Value v : call.getOperands())
                if (isa<cir::PointerType>(v.getType())) havoc(s, val(s, v));
            for (Value r : call->getResults()) s.vals[r] = fresh();
            return one(std::move(s));
        }
        clobberedBy(call, s);
        return one(std::move(s));
    }
    // Whether a path that left a function left it by a return: a function
    // of no result yields nothing, and nor does an abort, so the two are
    // told by the type, and a path that ends in neither goes on (which only
    // adds a way round to judge).
    static bool returned(const State &t, cir::FuncOp f) {
        return !t.yielded.empty() || isa<cir::VoidType>(f.getFunctionType().getReturnType()) ||
               f.getFunctionType().hasVoidReturn();
    }

    // ---- The verdict.

    struct Reason {
        enum Kind { None, Others, Counted, Walked, WalkedByOthers } kind = None;
        Sym variable = kNone, bound = kNone;
        int64_t step = 0;
        bool inclusive = false;
        bool constant = true;  // the step is
        bool chain = false;    // it goes along a chain of links
    };

    // What a variable of the loop's own held when the iteration started:
    // for a recursion, its parameter; for a loop, what is in its slot.
    struct Var {
        Sym key;     // the slot, or the parameter
        Sym before;  // its value when the iteration started
        Sym after;   // and when it goes round
    };

    bool equalOn(const State &s, Sym a, Sym b) const {
        if (a == b) return true;
        for (const Guard &g : s.guards) {
            auto cmp = dyn_cast_or_null<cir::CmpOp>(opOf(g.cond));
            if (!cmp || at(g.cond).args.size() != 2) continue;
            if ((g.holds ? cmp.getKind() : negate(cmp.getKind())) != cir::CmpOpKind::eq) continue;
            const Sym x = at(g.cond).args[0], y = at(g.cond).args[1];
            if ((x == a && y == b) || (x == b && y == a)) return true;
        }
        return false;
    }
    // Whether an address is reached from a node, or from one this path
    // found equal to it.
    bool reachedFrom(const State &s, Sym addr, Sym node) const {
        return anyWithin(addr, [&](Sym a) { return equalOn(s, a, node); });
    }
    bool knownNotNull(const State &s, Sym v) const {
        return llvm::any_of(s.guards, [&](const Guard &g) { return g.holds && underMask(g.cond) == underMask(v); });
    }

    // The values an integer may have.
    struct Range {
        __int128 lo = -(static_cast<__int128>(1) << 100), hi = static_cast<__int128>(1) << 100;
        static Range of(Type t) {
            Range r;
            auto i = dyn_cast_or_null<cir::IntType>(t);
            if (!i || i.getWidth() > 64) return r;
            const unsigned w = i.getWidth();
            r.lo = i.isSigned() ? -(static_cast<__int128>(1) << (w - 1)) : 0;
            r.hi = (static_cast<__int128>(1) << (i.isSigned() ? w - 1 : w)) - 1;
            return r;
        }
        bool holds(const Range &o) const { return lo <= o.lo && o.hi <= hi; }
        void meet(const Range &o) { lo = std::max(lo, o.lo), hi = std::min(hi, o.hi); }
    };
    // What a value is at most and at least, by its type and by the types it
    // was widened from, and on this path by the constants it was found to
    // be under.
    Range rangeOf(const State &s, Sym v) const {
        if (auto k = asInt(v)) return Range{*k, *k};
        Range r = Range::of(types.lookup(v));
        for (Sym x = v;;) {
            auto c = dyn_cast_or_null<cir::CastOp>(opOf(x));
            if (!c || c.getKind() != cir::CastKind::integral) break;
            const Range from = Range::of(c.getSrc().getType());
            if (!Range::of(c.getType()).holds(from)) break;  // may change it
            r.meet(from);
            x = at(x).args[0];
        }
        for (const Guard &g : s.guards) {
            auto cmp = dyn_cast_or_null<cir::CmpOp>(opOf(g.cond));
            if (!cmp || at(g.cond).args.size() != 2) continue;
            Sym a = at(g.cond).args[0], b = at(g.cond).args[1];
            cir::CmpOpKind kind = g.holds ? cmp.getKind() : negate(cmp.getKind());
            if (a != v) std::swap(a, b), kind = mirror(kind);
            auto k = asInt(b);
            if (a != v || !k) continue;
            if (kind == cir::CmpOpKind::lt) r.hi = std::min<__int128>(r.hi, static_cast<__int128>(*k) - 1);
            if (kind == cir::CmpOpKind::le) r.hi = std::min<__int128>(r.hi, *k);
            if (kind == cir::CmpOpKind::gt) r.lo = std::max<__int128>(r.lo, static_cast<__int128>(*k) + 1);
            if (kind == cir::CmpOpKind::ge) r.lo = std::max<__int128>(r.lo, *k);
        }
        return r;
    }

    // How a value comes from what a variable held: before + by, by its own
    // steps.
    struct Steps {
        int64_t by = 0;
        // Not a constant: at least `by`, which is positive, and at most
        // `most`.
        bool constant = true;
        __int128 most = 0;
        // No step leaves its type (signed arithmetic, whose overflow is
        // undefined), nor is the sum cut to a narrower one.
        bool noWrap = true;
        // The values every type on the way has. A counter goes round when it
        // leaves them.
        Range range;
    };
    std::optional<Steps> advance(const State &s, Sym from, Sym to) const {
        Steps r;
        for (unsigned guard = 0; guard < 32; ++guard) {
            r.range.meet(Range::of(types.lookup(to)));
            if (to == from) return r;
            const Expr &e = at(to);
            if (e.kind == Expr::Element && e.n == 1) {
                auto i = asInt(e.args[1]);
                if (!i) return std::nullopt;
                r.by += *i;
                to = e.args[0];
                continue;
            }
            Operation *op = opOf(to);
            if (!op) return std::nullopt;
            if (auto c = dyn_cast<cir::CastOp>(op); c && c.getKind() == cir::CastKind::integral) {
                auto src = cast<cir::IntType>(c.getSrc().getType()), dst = cast<cir::IntType>(c.getType());
                r.range.meet(Range::of(src));
                r.range.meet(Range::of(dst));
                if (dst.getWidth() < src.getWidth()) r.noWrap = false;
                to = e.args[0];
                continue;
            }
            if (auto i = dyn_cast<cir::IncOp>(op)) {
                r.noWrap &= i.getNoSignedWrap();
                ++r.by, to = e.args[0];
                continue;
            }
            if (auto i = dyn_cast<cir::DecOp>(op)) {
                r.noWrap &= i.getNoSignedWrap();
                --r.by, to = e.args[0];
                continue;
            }
            auto add = dyn_cast<cir::AddOp>(op);
            auto sub = dyn_cast<cir::SubOp>(op);
            if (!add && !sub) return std::nullopt;
            r.noWrap &= add ? add.getNoSignedWrap() : sub.getNoSignedWrap();
            Sym on = e.args[0], x = e.args[1];
            if (add && !contains(on, from)) std::swap(on, x);
            if (auto k = asInt(x)) {
                r.by += add ? *k : -*k;
            } else {
                // Added, and found, or clamped, to be at least one.
                const Range step = rangeOf(s, x);
                if (!add || !r.constant || step.lo < 1) return std::nullopt;
                r.constant = false;
                r.by += 1;
                r.most = step.hi;
            }
            to = on;
        }
        return std::nullopt;
    }
    // Whether an expression has the same value at the end of the iteration:
    // made of constants, values from before the loop, and variables and
    // memory the iteration did not write.
    bool unchanged(State &s, Sym v) {
        return !anyWithin(v, [&](Sym a) {
            const Expr::Kind k = at(a).kind;
            if (k == Expr::Start) {
                const Sym from = at(a).args[0];
                return load(s, from) != a;
            }
            return k == Expr::Read || k == Expr::Fresh;
        });
    }

    // Whether the way round moved the variable on towards a bound it is
    // tested against.
    std::optional<Reason> counted(State &s, const Var &v) {
        const auto step = advance(s, v.before, v.after);
        if (!step || step->by == 0) return std::nullopt;
        const int64_t k = step->by;
        const __int128 most = step->constant ? (k > 0 ? k : -static_cast<__int128>(k)) : step->most;
        for (const Guard &g : s.guards) {
            // By one, and tested not to be at zero, which every type has.
            if (g.holds && step->constant && (k == 1 || k == -1))
                if (auto off = advance(s, v.before, underBool(g.cond));
                    off && off->constant && (off->by == 0 || off->by == k))
                    return Reason{Reason::Counted, v.key, kNone, k, false};
            auto cmp = dyn_cast_or_null<cir::CmpOp>(opOf(g.cond));
            if (!cmp || at(g.cond).args.size() != 2) continue;
            Sym a = at(g.cond).args[0], b = at(g.cond).args[1];
            cir::CmpOpKind kind = cmp.getKind();
            if (!g.holds) kind = negate(kind);
            auto off = advance(s, v.before, a);
            if (!off) {
                off = advance(s, v.before, b);
                if (!off) continue;
                std::swap(a, b);
                kind = mirror(kind);
            }
            // Tested before the step, or after it.
            if (!off->constant || (off->by != 0 && off->by != k)) continue;
            if (!unchanged(s, b)) continue;
            // The counter must be able to reach its bound: one that leaves
            // its type first (a byte counted to 1000, an unsigned number to
            // the largest there is, a stride past the end of the type) goes
            // round and round below it.
            Range in = step->range;
            in.meet(off->range);
            const bool noWrap = step->noWrap && off->noWrap;
            const Range bound = rangeOf(s, b);
            bool reaches = false;
            switch (kind) {
            case cir::CmpOpKind::lt: reaches = k > 0 && (noWrap || bound.hi - 1 + most <= in.hi); break;
            case cir::CmpOpKind::le: reaches = k > 0 && (noWrap || bound.hi + most <= in.hi); break;
            case cir::CmpOpKind::gt: reaches = k < 0 && (noWrap || bound.lo + 1 - most >= in.lo); break;
            case cir::CmpOpKind::ge: reaches = k < 0 && (noWrap || bound.lo - most >= in.lo); break;
            case cir::CmpOpKind::ne:
                reaches = step->constant && (k == 1 || k == -1) && (noWrap || in.holds(bound));
                break;
            default: break;
            }
            if (reaches)
                return Reason{Reason::Counted, v.key, b, k, kind == cir::CmpOpKind::le || kind == cir::CmpOpKind::ge,
                              step->constant};
        }
        return std::nullopt;
    }
    // Under what makes a truth of a number.
    Sym underBool(Sym v) const {
        for (;;) {
            auto c = dyn_cast_or_null<cir::CastOp>(opOf(v));
            if (!c || (c.getKind() != cir::CastKind::int_to_bool && c.getKind() != cir::CastKind::bool_to_int)) return v;
            v = at(v).args[0];
        }
    }
    static cir::CmpOpKind negate(cir::CmpOpKind k) {
        switch (k) {
        case cir::CmpOpKind::lt: return cir::CmpOpKind::ge;
        case cir::CmpOpKind::le: return cir::CmpOpKind::gt;
        case cir::CmpOpKind::gt: return cir::CmpOpKind::le;
        case cir::CmpOpKind::ge: return cir::CmpOpKind::lt;
        case cir::CmpOpKind::eq: return cir::CmpOpKind::ne;
        case cir::CmpOpKind::ne: return cir::CmpOpKind::eq;
        default: return k;
        }
    }
    static cir::CmpOpKind mirror(cir::CmpOpKind k) {
        switch (k) {
        case cir::CmpOpKind::lt: return cir::CmpOpKind::gt;
        case cir::CmpOpKind::le: return cir::CmpOpKind::ge;
        case cir::CmpOpKind::gt: return cir::CmpOpKind::lt;
        case cir::CmpOpKind::ge: return cir::CmpOpKind::le;
        default: return k;
        }
    }

    // What a condition tests, under its negations and its comparisons with
    // zero or null.
    Sym tested(Sym c) const {
        for (;;) {
            Operation *op = opOf(c);
            if (isa_and_nonnull<cir::NotOp, cir::CastOp>(op)) {
                c = at(c).args[0];
                continue;
            }
            auto cmp = dyn_cast_or_null<cir::CmpOp>(op);
            if (!cmp || at(c).args.size() != 2 ||
                (cmp.getKind() != cir::CmpOpKind::eq && cmp.getKind() != cir::CmpOpKind::ne))
                return underMask(c);
            const auto a = asBool(at(c).args[0]), b = asBool(at(c).args[1]);
            if (b && !*b) c = at(c).args[0];
            else if (a && !*a) c = at(c).args[1];
            else return underMask(c);
        }
    }
    // Whether a way round along a chain of links goes round for something
    // other than the chain's end: a condition that would have left the
    // loop, on what may be otherwise next time. A list whose last link is
    // null ends all the same. A circle, which has no null for the test to
    // find, does not, and then it is that condition the loop waits for: a
    // ring of slots searched for a free one. The links alone cannot tell
    // the two apart, so such a search is no reason. `mine`: the conditions
    // that are about the chain. `keys`: a condition on what a node was made
    // with and keeps (a key) is none either: nobody frees or fills such a
    // node, and a circle of them would be searched for ever in any program.
    bool searches(State &s, bool keys, llvm::function_ref<bool(const Guard &)> mine) {
        return llvm::any_of(s.guards, [&](const Guard &g) {
            return left.contains({g.cond, !g.holds}) && !mine(g) && !(keys ? settled(s, g.cond) : unchanged(s, g.cond));
        });
    }
    // Whether a value is made of what does not change: as unchanged, but
    // that a field nothing writes once its object is made is what it was,
    // whatever way led to the object.
    bool settled(State &s, Sym v) {
        llvm::SmallVector<Sym, 8> work{v};
        llvm::DenseSet<Sym> seen;
        while (!work.empty()) {
            const Sym x = work.pop_back_val();
            if (!seen.insert(x).second) continue;
            const Expr e = at(x);
            if (e.kind == Expr::Read || e.kind == Expr::Fresh) return false;
            if (e.kind == Expr::Start) {
                const Expr a = at(e.args[0]);
                if (a.kind == Expr::Member && a.key && facts.setOnce(Type::getFromOpaquePointer(a.key), a.n, module()))
                    continue;
                if (load(s, e.args[0]) != x) return false;
            }
            work.append(e.args.begin(), e.args.end());
        }
        return true;
    }

    // Whether the way round moved a pointer of the loop's own to a link of
    // the node it was at, having found one or the other not null.
    std::optional<Reason> walked(State &s, const Var &v) {
        const Sym from = loadedFrom(v.after), node = underMask(v.before);
        if (from == kNone || v.after == v.before) return std::nullopt;
        // The node it was at, or the one it goes on to.
        const Sym next = underMask(v.after);
        if (!contains(from, node) || !(knownNotNull(s, v.before) || knownNotNull(s, v.after))) return std::nullopt;
        if (searches(s, /*keys=*/true, [&](const Guard &g) {
                const Sym t = tested(g.cond);
                return t == node || t == next;
            })) {
            searched = true;
            return std::nullopt;
        }
        // A link read plainly is the thread's own data; one read atomically
        // may be a chain other threads add to.
        const bool atomic = at(underMask(v.after)).kind == Expr::Read;
        return Reason{atomic ? Reason::WalkedByOthers : Reason::Walked, v.key, kNone, 0, false};
    }
    // Whether it tried to move a location on by one link. What it may go
    // round for is the link, which was not null, and that the location was
    // at another's value (the head at the tail's), which the move undoes.
    bool helped(State &s, const Moved &m) {
        const Sym link = loadedFrom(m.to), node = underMask(m.from);
        if (link == kNone || m.to == m.from || !reachedFrom(s, link, node) || !knownNotNull(s, m.to)) return false;
        const bool other = searches(s, /*keys=*/false, [&](const Guard &g) {
            if (tested(g.cond) == underMask(m.to)) return true;
            auto cmp = dyn_cast_or_null<cir::CmpOp>(opOf(g.cond));
            if (!cmp || (g.holds ? cmp.getKind() : negate(cmp.getKind())) != cir::CmpOpKind::eq) return false;
            return underMask(at(g.cond).args[0]) == node || underMask(at(g.cond).args[1]) == node;
        });
        searched |= other;
        return !other;
    }
    bool searched = false;

    std::vector<Var> variables(State &end, const State &start) {
        std::vector<Var> out;
        if (self) {
            for (auto [i, a] : llvm::enumerate(self.getBody().front().getArguments())) {
                const Sym key = leaf(a.getAsOpaquePointer());
                const Sym before = i < start.next.size() ? start.next[i] : key;
                if (i < end.next.size()) out.push_back({key, before, end.next[i]});
            }
            return out;
        }
        for (auto &[addr, v] : end.mem) {
            if (at(addr).kind != Expr::Slot) continue;
            State was = start;
            out.push_back({addr, load(was, addr), v});
        }
        return out;
    }

    PathVerdict judge(llvm::function_ref<std::vector<State>(State)> once) {
        PathVerdict v;
        auto failed = [&] {
            v = PathVerdict{};
            v.gaveUp = true;
            return v;
        };
        State anywhere;
        std::vector<State> first = once(std::move(anywhere));
        if (gaveUp) return failed();
        // The states an iteration starts from, but for the first: the end of
        // one that started from anywhere. Alike ones are taken once.
        std::vector<State> starts;
        for (State &s : first) {
            if (s.how != How::Round) continue;
            State t;
            t.mem = s.mem;
            t.clobbers = s.clobbers;
            t.next = s.next;
            for (const Seen &r : s.seen) t.seen.push_back({r.location, r.value, false});
            starts.push_back(std::move(t));
        }
        if (starts.size() > 32) return failed();
        v.finite = true;
        bool sameCounter = true;
        std::optional<Reason> counter;
        struct Own {
            std::vector<Var> vars;
            Reason reason;
            State end;
        };
        std::vector<Own> own;
        for (const State &start : starts) {
            left.clear();
            std::vector<State> ends = once(start);
            for (const State &s : ends)
                if (s.how != How::Round) leaves(s);
            for (State &s : ends) {
                if (s.how != How::Round) continue;
                Reason why = reasonOf(s, start);
                v.chain |= why.chain || why.kind == Reason::Walked || why.kind == Reason::WalkedByOthers;
                if (why.kind == Reason::None) {
                    v.finite = false;
                    v.searches = searched;
                    v.at = s.lastAtomic;
                    if (gaveUp) return failed();
                    // The most telling way round: one with an atomic on it.
                    if (v.at) return v;
                    continue;
                }
                if (why.kind == Reason::Others) {
                    v.byOthers = true;
                    sameCounter = false;
                    continue;
                }
                if (why.kind == Reason::WalkedByOthers) v.byOthers = true;
                if (why.kind != Reason::Counted || why.bound == kNone || !asInt(why.bound) || !why.constant)
                    sameCounter = false;
                if (counter && (counter->variable != why.variable || counter->bound != why.bound ||
                                counter->step != why.step || counter->inclusive != why.inclusive))
                    sameCounter = false;
                counter = why;
                own.push_back({variables(s, start), why, std::move(s)});
            }
            if (gaveUp) return failed();
        }
        if (!v.finite) return v;
        // What one way round moves on, no other of the loop's own may move
        // back: two counters that reset each other never end.
        for (const Own &a : own)
            for (Own &b : own) {
                if (a.reason.bound != kNone && !unchanged(b.end, a.reason.bound)) return unreasoned(v, b.end);
                for (const Var &x : b.vars) {
                    if (x.key != a.reason.variable || x.after == x.before) continue;
                    if (a.reason.kind == Reason::Counted) {
                        auto k = advance(b.end, x.before, x.after);
                        if (!k || (k->by > 0) != (a.reason.step > 0)) return unreasoned(v, b.end);
                    } else if (!walked(b.end, x)) {
                        return unreasoned(v, b.end);
                    }
                }
            }
        if (sameCounter && counter && at(counter->variable).kind == Expr::Slot) {
            v.counter = Value::getFromOpaquePointer(at(counter->variable).key).getDefiningOp();
            v.bound = *asInt(counter->bound);
            v.step = counter->step;
            v.inclusive = counter->inclusive;
        }
        return v;
    }
    static PathVerdict unreasoned(PathVerdict v, const State &s) {
        v.finite = false;
        v.at = s.lastAtomic;
        return v;
    }

    Reason reasonOf(State &s, const State &start) {
        if (s.changed) return Reason{Reason::Others};
        for (const Moved &m : s.moves)
            if (helped(s, m)) return Reason{Reason::Others, kNone, kNone, 0, false, true, /*chain=*/true};
        for (const Var &v : variables(s, start)) {
            if (auto r = counted(s, v)) return *r;
        }
        for (const Var &v : variables(s, start))
            if (auto r = walked(s, v)) return *r;
        return Reason{};
    }
};

} // namespace

namespace mlir::wtc {

bool LoopPaths::escapes(cir::AllocaOp slot) {
    auto it = escaped.find(slot);
    if (it != escaped.end()) return it->second;
    const bool e = goesOn(slot.getResult(), /*variable=*/true);
    return escaped[slot] = e;
}

bool LoopPaths::keeps(cir::FuncOp f, unsigned i) {
    if (!f) return true;
    if (f.getBody().empty() || cir::isInterposableLinkage(f.getLinkage())) return !touchesOnlyItsArguments(f);
    Block &entry = f.getBody().front();
    if (i >= entry.getNumArguments()) return true;
    auto [it, fresh] = kept.try_emplace({f, i}, true);  // a call back into it is taken to keep it
    if (!fresh) return it->second;
    const bool k = goesOn(entry.getArgument(i), /*variable=*/false);
    return kept[{f, i}] = k;
}

// Whether an address goes anywhere but to the accesses made through it. A
// variable's kept in a pointer or a reference is out: what is written
// through that names no variable.
bool LoopPaths::goesOn(Value address, bool variable) {
    llvm::SmallVector<Value, 8> work{address};
    llvm::DenseSet<Value> seen;
    while (!work.empty()) {
        Value v = work.pop_back_val();
        if (!seen.insert(v).second) continue;
        if (seen.size() > 256) return true;
        for (OpOperand &use : v.getUses()) {
            Operation *u = use.getOwner();
            if (auto st = dyn_cast<cir::StoreOp>(u)) {
                if (st.getValue() != v) continue;
                // A parameter kept in a variable of the function's own that
                // is only read back: on with what is read. Any other place,
                // and it is out.
                auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
                if (!slot || variable) return true;
                for (Operation *w : slot->getUsers()) {
                    if (auto ld = dyn_cast<cir::LoadOp>(w)) work.push_back(ld.getResult());
                    else if (auto other = dyn_cast<cir::StoreOp>(w); other && other.getAddr() == slot.getResult() &&
                                                                     other.getValue() != slot.getResult())
                        continue;
                    else if (!isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(w)) return true;
                }
                continue;
            }
            if (auto c = dyn_cast<cir::CallOp>(u)) {
                // The object of an atomic operation, or what it expects; the
                // value it stores is published.
                if (const AtomicCall a = atomicCall(c)) {
                    const unsigned i = use.getOperandNumber();
                    if (i == a.object || (a.kind == AtomicCall::Cas && i == a.expected) || (i == 0 && a.object == 1)) continue;
                    return true;
                }
                cir::FuncOp f = lookupCallee(c);
                if (!f || keeps(f, use.getOperandNumber())) return true;
                continue;
            }
            if (auto k = dyn_cast<cir::CastOp>(u)) {
                if (k.getKind() == cir::CastKind::ptr_to_int) return true;
                if (isa<cir::PointerType>(k.getType())) work.push_back(k.getResult());
                continue;
            }
            if (isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp, cir::BaseClassAddrOp,
                    cir::DerivedClassAddrOp>(u)) {
                work.push_back(u->getResult(0));
                continue;
            }
            if (isa<cir::LoadOp, cir::CopyOp, cir::LifetimeStartOp, cir::LifetimeEndOp, cir::CmpOp, cir::PtrDiffOp,
                    cir::MemCpyOp, cir::MemMoveOp, cir::MemSetOp, cir::PrefetchOp, cir::GetBitfieldOp,
                    cir::SetBitfieldOp, cir::AtomicFetchOp>(u))
                continue;
            if (auto x = dyn_cast<cir::AtomicXchgOp>(u); x && x.getVal() != v) continue;
            if (auto x = dyn_cast<cir::AtomicCmpXchgOp>(u); x && x.getDesired() != v) continue;
            // A queue's operation reads or fills the element it is handed.
            if (isa<ProgressOpInterface>(u)) continue;
            return true;
        }
    }
    return false;
}

// The fields and the objects the module writes after they are made.
void LoopPaths::findWrites(ModuleOp module) {
    haveWrites = true;
    // Memory nobody else has seen: a variable, or what this code allocated.
    auto fresh = [](Value a) {
        for (unsigned guard = 0; guard < 64; ++guard) {
            a = traceToRoot(a);
            Operation *d = a.getDefiningOp();
            if (isa_and_nonnull<cir::AllocaOp>(d)) return true;
            if (auto c = dyn_cast_or_null<cir::CallOp>(d)) return static_cast<bool>(allocationBehind(c));
            if (!isa_and_nonnull<cir::CastOp, cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp,
                                 cir::BaseClassAddrOp>(d))
                return false;
            a = d->getOperand(0);
        }
        return false;
    };
    module.walk([&](Operation *op) {
        if (auto m = dyn_cast<cir::GetMemberOp>(op)) {
            const Type record = m.getAddrTy().getPointee();
            auto f = op->getParentOfType<cir::FuncOp>();
            auto made = f ? dyn_cast_or_null<cir::CXXCtorAttr>(f.getFuncInfoAttr()) : cir::CXXCtorAttr();
            if ((made && made.getType() == record) || fresh(m.getAddr())) return;
            // Read, and nothing else: any other use may write.
            for (OpOperand &u : m.getResult().getUses())
                if (!isa<cir::LoadOp, cir::GetBitfieldOp>(u.getOwner())) {
                    writtenLater.insert({record, static_cast<unsigned>(m.getIndex())});
                    break;
                }
            return;
        }
        Value whole;
        if (isa<cir::CopyOp, cir::MemCpyOp, cir::MemMoveOp, cir::MemSetOp>(op)) whole = op->getOperand(0);
        else if (auto st = dyn_cast<cir::StoreOp>(op); st && isa<cir::RecordType>(st.getValue().getType()))
            whole = st.getAddr();
        if (!whole || fresh(whole)) return;
        while (auto c = whole.getDefiningOp<cir::CastOp>()) {
            if (!isa<cir::PointerType>(c.getSrc().getType())) break;
            whole = c.getSrc();
        }
        overwritten.push_back(cast<cir::PointerType>(whole.getType()).getPointee());
    });
}

bool LoopPaths::setOnce(Type record, unsigned member, ModuleOp module) {
    auto r = dyn_cast_or_null<cir::RecordType>(record);
    if (!r || r.isUnion() || !module) return false;
    if (!haveWrites) findWrites(module);
    return !writtenLater.contains({record, member}) &&
           llvm::none_of(overwritten, [&](Type t) { return holdsByValue(t, record) || holdsByValue(record, t); });
}

PathVerdict LoopPaths::ofLoop(Operation *loop) { return Reader(*this).loop(loop); }

PathVerdict LoopPaths::ofRecursion(cir::FuncOp f) { return Reader(*this).recursion(f); }

unsigned LoopPaths::writesOf(cir::FuncOp f) {
    if (!f) return memory | atomics;
    if (auto it = writes.find(f); it != writes.end()) return it->second;
    if (f.getBody().empty() || cir::isInterposableLinkage(f.getLinkage()))
        return writes[f] = touchesOnlyItsArguments(f) ? memory : memory | atomics;
    writes[f] = memory | atomics;  // what a call back into it is taken to write
    unsigned w = nothing;
    f.walk([&](Operation *op) {
        if (auto c = dyn_cast<cir::CallOp>(op)) {
            const AtomicCall a = atomicCall(c);
            w |= a.kind == AtomicCall::None ? writesOf(lookupCallee(c))
                 : a.kind == AtomicCall::Load ? nothing
                 : a.kind == AtomicCall::Cas  ? memory | atomics
                                              : atomics;
        } else {
            w |= writesOfOp(op);
        }
        return w == (memory | atomics) ? WalkResult::interrupt() : WalkResult::advance();
    });
    return writes[f] = w;
}

} // namespace mlir::wtc
