// --wtc-path-report=root=F: what memory the path from F on touches, and
// which other threads' code touches it too. A report, for a person who
// wants to move, defer or merge work on a latency path and asks who would
// see it; nothing is rewritten.
//
// The unit is a field of a class (or a global variable), not an object:
// two objects of one class are one to the report, so it may name a thread
// that only ever touches the other object, and never the reverse. The sets
// of PointsTo.h would tell them apart, and do not finish on a program of a
// hundred thousand lines.
//
// For every field the path names, outside constructors, destructors and
// objects local to a function:
//
//   private    no other thread's code names it;
//   main       only main's does: as the program starts, once it has
//              stopped, or in between, which the report cannot tell;
//   read-only  other threads' code reads it, and nothing but start-up
//              (constructors, main) writes it;
//   kept       its address is stored in an object (a lambda that captures
//              it by reference): whoever has the object may use it;
//   shared     another thread's code writes it, or reads what the path
//              writes; the functions are named, with the entry point of a
//              thread each is reached from.
//
// An entry point is a function no code here calls: main, what a std::thread
// runs, a callback a library calls (one whose address goes straight to a
// function with no body here is one even if it is called here too). The
// path's own thread is the entry point F is reached from; with several, each
// is another thread to the others. An entry point is taken for one thread:
// what a loop starts many times, or a library calls from a pool, is not.
//
// A class the program copies (OrderInfo, a tick) is a value: its fields
// are touched wherever a copy is, which says nothing. Such classes are
// listed once; the field that holds them stands for them.
//
// A call through a pointer, a std::function's among them, may reach every
// function of its type whose address the program takes; a virtual one, every
// override. A pointer to a member function is not followed: what it calls is
// an entry point of its own. Nor is an access through a pointer of another
// type, or code the module does not have. Locks and the order in which
// threads start and stop are not read.

#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/Transforms/VirtualCalls.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Demangle/Demangle.h"

#include <map>
#include <string>

using namespace mlir;
using namespace mlir::wtc;

namespace {

// Kept: its address is stored somewhere other than a local reference, a
// lambda's capture say, and may be used where the field is not named.
enum Touch : unsigned { kNone = 0, kRead = 1, kWrite = 2, kKept = 4 };

std::string pretty(cir::FuncOp f) { return llvm::demangle(f.getSymName().str()); }

// A function's name without its last parameter list, for a remark:
// "f(int)::$_0::operator()" for a lambda's call.
std::string shortName(cir::FuncOp f) {
    const std::string n = pretty(f);
    const size_t close = n.rfind(')');
    if (close == std::string::npos || StringRef(n).substr(close + 1).contains("::")) return n;
    unsigned depth = 0;
    for (size_t i = close + 1; i-- > 0;) {
        if (n[i] == ')') ++depth;
        if (n[i] == '(' && --depth == 0) return n.substr(0, i);
    }
    return n;
}

bool isLibrary(StringRef name) {
    // A name of the implementation's own, too: __pthread_mutex_s, _Guard.
    return name.starts_with("std::") || name.starts_with("_");
}

struct Access {
    unsigned touch = kNone;
    Operation *first = nullptr;
    Operation *firstWrite = nullptr;
    Operation *kept = nullptr;
};

class PathReportPass : public PassWrapper<PathReportPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(PathReportPass)
    PathReportPass() = default;
    PathReportPass(const PathReportPass &other) : PassWrapper(other) {}
    StringRef getArgument() const final { return "wtc-path-report"; }
    StringRef getDescription() const final {
        return "Say what memory a path touches and which other threads' code touches it too";
    }
    Option<std::string> root{*this, "root", llvm::cl::init(""),
                             llvm::cl::desc("The function the path begins at, by its qualified name or its symbol")};
    Option<unsigned> show{*this, "show", llvm::cl::init(4),
                          llvm::cl::desc("How many functions of other threads to name for each field (default 4)")};

    void runOnOperation() override;

private:
    using Key = std::pair<std::string, std::string>;  // class (empty: a global), field

    void graph();
    std::string entryName(Operation *e);
    void accesses(cir::FuncOp f);
    void follow(Value addr, Access &a, unsigned depth = 0);
    void values();
    llvm::DenseSet<Operation *> from(Operation *f);

    ModuleOp module;
    llvm::SmallVector<cir::FuncOp> live;
    llvm::DenseMap<Operation *, llvm::SetVector<Operation *>> callees;
    llvm::DenseSet<Operation *> called, taken, handedOut;
    llvm::SmallVector<Operation *> starting;     // functions that start a thread
    llvm::DenseSet<Operation *> reachesStart;    // and those that may call one
    std::map<Key, llvm::MapVector<Operation *, Access>> fields;
    llvm::StringSet<> copied;
    // Of those, what each function does to one it did not make itself.
    llvm::StringMap<llvm::DenseMap<Operation *, unsigned>> byReference;
};

// Calls, direct and virtual, among the functions that may run at all.
void PathReportPass::graph() {
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> refers;
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 2>> takes;
    llvm::DenseSet<Operation *> alive;
    llvm::SmallVector<Operation *> work, tables;
    auto mark = [&](Operation *o) {
        if (isa_and_nonnull<cir::FuncOp>(o) && alive.insert(o).second) work.push_back(o);
    };
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &use : *uses) {
            auto to = symbolIn<cir::FuncOp>(module, use.getSymbolRef().getRootReference());
            if (!to || to.getBody().empty()) continue;
            Operation *user = use.getUser();
            Operation *in = isa<cir::FuncOp>(user) ? user : user->getParentOfType<cir::FuncOp>().getOperation();
            if (!in) {
                mark(to);
                // A table of functions, not a class's virtual ones.
                auto g = dyn_cast<cir::GlobalOp>(user);
                if (g && !g.getSymName().starts_with("_ZT")) tables.push_back(to);
                continue;
            }
            refers[in].push_back(to);
            if (!isa<cir::CallOp>(user)) takes[in].push_back(to);
        }
    for (llvm::StringRef list : {"cir.global_ctors", "cir.global_dtors"})
        if (auto a = module->getAttrOfType<ArrayAttr>(list))
            for (Attribute x : a) {
                if (auto c = dyn_cast<cir::GlobalCtorAttr>(x)) mark(symbolIn<cir::FuncOp>(module, c.getName()));
                if (auto d = dyn_cast<cir::GlobalDtorAttr>(x)) mark(symbolIn<cir::FuncOp>(module, d.getName()));
            }
    auto main = symbolIn<cir::FuncOp>(module, "main");
    for (cir::FuncOp f : module.getOps<cir::FuncOp>())
        // Without main the module is part of a program: all of it may run.
        if (!f.getBody().empty() && (!main || f == main)) mark(f);
    while (!work.empty()) {
        Operation *o = work.pop_back_val();
        for (Operation *to : refers.lookup(o)) mark(to);
    }

    // What a call through a pointer may reach: any function of its type
    // whose address the program takes. A std::function's call reaches the
    // handlers of its own signature this way.
    llvm::DenseMap<Type, llvm::SmallVector<cir::FuncOp, 4>> byType;
    VirtualCallees virtuals(module);
    auto take = [&](Operation *g) {
        if (taken.insert(g).second) byType[cast<cir::FuncOp>(g).getFunctionType()].push_back(cast<cir::FuncOp>(g));
    };
    llvm::for_each(tables, take);
    // The structs whose address goes to a function without a body here:
    // that function may call what is stored in one (sigaction's handler).
    llvm::DenseSet<Type> goesOut;
    auto record = [](Value v) {
        v = traceToLocalRoot(v);
        while (auto gm = v.getDefiningOp<cir::GetMemberOp>()) v = traceToLocalRoot(gm.getAddr());
        auto pt = dyn_cast<cir::PointerType>(v.getType());
        return pt ? pt.getPointee() : Type();
    };
    for (cir::FuncOp f : module.getOps<cir::FuncOp>()) {
        if (!alive.contains(f)) continue;
        live.push_back(f);
        llvm::for_each(takes.lookup(f), take);
        f.walk([&](cir::CallOp call) {
            cir::FuncOp g = lookupCallee(call);
            if (!g || !g.getBody().empty()) return;
            const StringRef n = g.getSymName();
            if (n == "pthread_create" || n.contains("_M_start_thread")) starting.push_back(f);
            if (touchesOnlyItsArguments(g)) return;
            for (Value arg : call.getArgOperands())
                if (auto r = dyn_cast_or_null<cir::RecordType>(record(arg))) goesOut.insert(r);
        });
    }
    for (cir::FuncOp f : live) {
        // An address handed straight to a function without a body here (a
        // signal's handler): called from there, whatever else calls it.
        f.walk([&](cir::GetGlobalOp gg) {
            auto g = symbolIn<cir::FuncOp>(module, gg.getName());
            if (!g) return;
            for (Operation *u : gg.getResult().getUsers()) {
                if (auto st = dyn_cast<cir::StoreOp>(u); st && goesOut.contains(record(st.getAddr()))) handedOut.insert(g);
                auto call = dyn_cast<cir::CallOp>(u);
                cir::FuncOp to = call ? lookupCallee(call) : cir::FuncOp();
                if (to && to.getBody().empty()) handedOut.insert(g);
            }
        });
        f.walk([&](cir::CallOp call) {
            auto add = [&](cir::FuncOp g) {
                if (!g || g.getBody().empty()) return;
                callees[f].insert(g);
                called.insert(g);
            };
            add(lookupCallee(call));
            if (!call.isIndirect()) return;
            if (VirtualCallees::isVirtual(call)) {
                for (cir::FuncOp g : virtuals.visibleTargets(call)) add(g);
            } else if (auto pt = dyn_cast<cir::PointerType>(call->getOperand(0).getType())) {
                for (cir::FuncOp g : byType.lookup(pt.getPointee())) add(g);
            }
        });
    }
}

// Marks what may call a function that starts a thread: an object in its
// frame may be another thread's as well.
static llvm::DenseSet<Operation *> callersOf(
    llvm::ArrayRef<Operation *> to, const llvm::DenseMap<Operation *, llvm::SetVector<Operation *>> &callees) {
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> callers;
    for (auto &[f, gs] : callees)
        for (Operation *g : gs) callers[g].push_back(f);
    llvm::DenseSet<Operation *> in(to.begin(), to.end());
    llvm::SmallVector<Operation *> work(to.begin(), to.end());
    while (!work.empty())
        for (Operation *g : callers.lookup(work.pop_back_val()))
            if (in.insert(g).second) work.push_back(g);
    return in;
}

// An entry point as the program names it: a std::thread runs a function of
// the library's, whose name says little; the first of the program's own that
// it calls says which thread it is.
std::string PathReportPass::entryName(Operation *e) {
    llvm::SetVector<Operation *> near;
    near.insert(e);
    for (unsigned i = 0; i < near.size() && i < 64; ++i) {
        const std::string n = shortName(cast<cir::FuncOp>(near[i]));
        // A library template's name begins with what it returns.
        if (!isLibrary(n) && !StringRef(n).contains(" std::") && !StringRef(n).contains("&std::")) return n;
        for (Operation *g : callees.lookup(near[i])) near.insert(g);
    }
    return shortName(cast<cir::FuncOp>(e));
}

llvm::DenseSet<Operation *> PathReportPass::from(Operation *f) {
    llvm::DenseSet<Operation *> in{f};
    llvm::SmallVector<Operation *> work{f};
    while (!work.empty())
        for (Operation *g : callees.lookup(work.pop_back_val()))
            if (in.insert(g).second) work.push_back(g);
    return in;
}

// What is done through an address: read, written, or, handed to a function,
// what the function's kind allows it; and the operations that do it.
void PathReportPass::follow(Value addr, Access &a, unsigned depth) {
    auto add = [&](unsigned t, Operation *at) {
        a.touch |= t;
        if (!a.first) a.first = at;
        if ((t & kWrite) && !a.firstWrite) a.firstWrite = at;
        if ((t & kKept) && !a.kept) a.kept = at;
    };
    for (OpOperand &use : addr.getUses()) {
        Operation *u = use.getOwner();
        if (depth > 12) {
            add(kRead | kWrite | kKept, u);
        } else if (isa<cir::LoadOp>(u)) {
            add(kRead, u);
        } else if (auto st = dyn_cast<cir::StoreOp>(u)) {
            // Stored in a local pointer or reference, it is used where that
            // is; anywhere else, it is kept.
            auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            if (st.getAddr() == addr) add(kWrite, u);
            else if (!slot) add(kRead | kWrite | kKept, u);
            else
                for (Operation *user : slot->getUsers()) {
                    if (auto ld = dyn_cast<cir::LoadOp>(user)) follow(ld.getResult(), a, depth + 1);
                    // Handed on by reference: to a std::thread's
                    // constructor, say.
                    else if (!isa<cir::StoreOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
                        add(kRead | kWrite | kKept, user);
                }
        } else if (isa<cir::CastOp, cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp, cir::BaseClassAddrOp>(u)) {
            if (u->getOperand(0) == addr) follow(u->getResult(0), a, depth + 1);
            else add(kRead, u);
        } else if (auto call = dyn_cast<cir::CallOp>(u)) {
            // Through `this` of a const member function, only reads.
            cir::FuncOp g = lookupCallee(call);
            const std::string n = g ? pretty(g) : "";
            const bool reads = use.getOperandNumber() == 0 && StringRef(n).ends_with(" const");
            const bool keeps = StringRef(n).contains("std::ref<") || StringRef(n).contains("std::cref<") ||
                               StringRef(n).starts_with("std::reference_wrapper<");
            add(keeps ? kRead | kWrite | kKept : reads ? kRead : kRead | kWrite, u);
        } else if (!isa<cir::CmpOp>(u)) {
            llvm::SmallVector<MemoryAccess, 2> ma;
            memoryAccesses(u, ma);
            unsigned t = kNone;
            for (const MemoryAccess &m : ma)
                if (m.addr == addr) t |= m.isWrite ? kRead | kWrite : kRead;
            add(t ? t : kRead | kWrite, u);
        }
    }
}

// The classes the program copies: a whole one loaded, stored or copied, or
// a copy or move constructor or assignment of its own that may run.
void PathReportPass::values() {
    auto name = [](Type t) {
        auto r = dyn_cast_or_null<cir::RecordType>(t);
        return r && r.getName() ? r.getName().getValue() : StringRef();
    };
    for (cir::FuncOp f : live) {
        f.walk([&](Operation *op) {
            if (auto ld = dyn_cast<cir::LoadOp>(op)) copied.insert(name(ld.getResult().getType()));
            if (auto cp = dyn_cast<cir::CopyOp>(op))
                copied.insert(name(cast<cir::PointerType>(cp.getDst().getType()).getPointee()));
        });
        // C::C(C const&), C::operator=(C&&)
        const std::string n = pretty(f);
        const size_t open = n.rfind('(');
        if (open == std::string::npos || !StringRef(n).ends_with(")")) continue;
        StringRef param = StringRef(n).slice(open + 1, n.size() - 1);
        if (!param.consume_back("&&") && !param.consume_back(" const&")) continue;
        const StringRef head = StringRef(n).take_front(open);
        if (head.ends_with((param + "::operator=").str()) ||
            head.ends_with((param + "::" + param.rsplit("::").second).str()))
            copied.insert(param);
    }
    copied.erase("");
}

void PathReportPass::accesses(cir::FuncOp f) {
    const std::string own = shortName(f);
    auto structorOf = [&](StringRef cls) {
        StringRef last = cls.substr(cls.rfind("::") == StringRef::npos ? 0 : cls.rfind("::") + 2);
        return own == (cls + "::" + last).str() || own == (cls + "::~" + last).str();
    };
    // A lock is what the others take turns by. An object of the program's
    // own is told by its own fields.
    auto toldByOthers = [&](Type t) {
        auto m = dyn_cast<cir::RecordType>(t);
        if (!m || !m.getName()) return false;
        const StringRef n = m.getName().getValue();
        if (n.starts_with("std::")) return n.contains("mutex") || n.contains("condition_variable");
        return !isLibrary(n) && !n.starts_with("anon") && !copied.contains(n);
    };
    auto note = [&](Key k, Value addr, unsigned mask) {
        Access t;
        follow(addr, t);
        if (!(t.touch & mask)) return;
        Access &a = fields[k][f];
        a.touch |= t.touch & mask;
        if (!a.first) a.first = t.first;
        if ((mask & kWrite) && !a.firstWrite) a.firstWrite = t.firstWrite;
        if (!a.kept) a.kept = t.kept;
    };
    f.walk([&](Operation *op) {
        if (auto gg = dyn_cast<cir::GetGlobalOp>(op)) {
            auto g = symbolIn<cir::GlobalOp>(module, gg.getName());
            if (!g || g.getConstant() || toldByOthers(g.getSymType())) return;
            const std::string n = llvm::demangle(g.getSymName().str());
            if (isLibrary(n) || StringRef(n).starts_with("guard variable")) return;
            note({"", n}, gg.getResult(), ~0u);
            return;
        }
        auto gm = dyn_cast<cir::GetMemberOp>(op);
        if (!gm) return;
        auto r = dyn_cast<cir::RecordType>(cast<cir::PointerType>(gm.getAddr().getType()).getPointee());
        if (!r || !r.getName() || r.isUnion()) return;
        const StringRef cls = r.getName().getValue();
        if (isLibrary(cls) || cls.starts_with("anon")) return;
        if (toldByOthers(cast<cir::PointerType>(gm.getResult().getType()).getPointee())) return;
        Value base = traceToLocalRoot(gm.getAddr());
        while (auto up = base.getDefiningOp<cir::GetMemberOp>()) base = traceToLocalRoot(up.getAddr());
        // An object in the frame of a function that may start a thread can
        // be shared with it.
        if (base.getDefiningOp<cir::AllocaOp>() && !reachesStart.contains(f)) return;
        if (copied.contains(cls)) {
            Access t;
            follow(gm.getResult(), t);
            if (!structorOf(cls)) byReference[cls][f] |= t.touch;
            return;
        }
        // A constructor or destructor has the object to itself, but may keep
        // the address.
        note({cls.str(), gm.getName().str()}, gm.getResult(), structorOf(cls) ? unsigned(kKept) : ~0u);
    });
}

void PathReportPass::runOnOperation() {
    module = getOperation();
    const SymbolNames names(module);
    markAllAnalysesPreserved();
    cir::FuncOp start = symbolIn<cir::FuncOp>(module, StringRef(root));
    unsigned found = start ? 1 : 0;
    if (!start)
        for (cir::FuncOp f : module.getOps<cir::FuncOp>())
            if (!f.getBody().empty() && shortName(f) == root.getValue()) start = f, ++found;
    if (found != 1) {
        module.emitError() << "wtc: path: " << (found ? "several functions are" : "no function here is") << " named "
                           << root.getValue() << (found ? "; give the symbol" : "");
        return signalPassFailure();
    }
    graph();
    reachesStart = callersOf(starting, callees);
    values();
    for (cir::FuncOp f : live) accesses(f);

    const llvm::DenseSet<Operation *> path = from(start);
    // For every function, the entry points of other threads it is reached
    // from; the path's own are those that reach the root.
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 2>> others;
    llvm::SmallVector<Operation *> mine;
    auto reaches = [&](Operation *e) {
        for (Operation *f : from(e)) others[f].push_back(e);
    };
    for (cir::FuncOp e : live) {
        if (called.contains(e) && !handedOut.contains(e) && e.getSymName() != "main") continue;
        if (from(e).contains(start)) mine.push_back(e);
        else reaches(e);
    }
    // Two entry points that reach the path are two threads that may be on
    // it at once: each is another thread to the other.
    if (mine.size() > 1) llvm::for_each(mine, reaches);

    enum { Private, ReadOnly, Main, Shared, Kept };
    unsigned count[5] = {};
    llvm::StringSet<> valuesOnPath;
    for (Operation *f : path)
        f->walk([&](cir::GetMemberOp gm) {
            auto r = dyn_cast<cir::RecordType>(cast<cir::PointerType>(gm.getAddr().getType()).getPointee());
            if (r && r.getName() && !isLibrary(r.getName().getValue()) && copied.contains(r.getName().getValue()))
                valuesOnPath.insert(r.getName().getValue());
        });
    for (auto &[key, users] : fields) {
        Access here;
        for (auto &[f, a] : users)
            if (path.contains(f)) {
                here.touch |= a.touch;
                if (!here.first) here.first = a.first;
                if (!here.firstWrite) here.firstWrite = a.firstWrite;
            }
        if (!(here.touch & (kRead | kWrite))) continue;
        const std::string what = key.first.empty() ? "the global " + key.second : key.first + "::" + key.second;
        const bool writes = here.touch & kWrite;
        // The others that matter: whoever writes it, and where the path
        // writes, whoever reads it.
        llvm::SmallVector<std::pair<cir::FuncOp, Access *>> seen;
        bool any = false, otherWrites = false, beyondMain = false;
        Operation *kept = nullptr;
        for (auto &[f, a] : users) {
            if (a.kept && !kept) kept = a.kept;
            if (!(a.touch & (kRead | kWrite))) continue;
            auto it = others.find(f);
            if (it == others.end()) continue;
            any = true;
            const bool inMain = llvm::all_of(it->second, [](Operation *e) {
                const StringRef n = cast<cir::FuncOp>(e).getSymName();
                return n == "main" || n.starts_with("_GLOBAL__");  // global initialisers
            });
            const bool wrote = a.touch & kWrite;
            if (!writes && (!wrote || inMain)) continue;
            seen.push_back({cast<cir::FuncOp>(f), &a});
            if (!inMain) beyondMain = true, otherWrites |= wrote;
        }
        unsigned v = !any ? Private : seen.empty() ? ReadOnly : beyondMain ? Shared : Main;
        // An address kept may be used by code that does not name the field.
        if (v != Shared && kept) v = Kept;
        ++count[v];
        Operation *at = here.firstWrite ? here.firstWrite : here.first;
        auto d = at->emitRemark() << "wtc: path: " << what << (writes ? " written" : " read") << " here: ";
        if (v == Private) d << "no other thread's code names it";
        if (v == ReadOnly) d << "other threads' code only reads it";
        if (v == Main) d << "of the others only main's thread names it";
        if (v == Kept) {
            d << "its address is kept, and may be used where it is not named";
            d.attachNote(kept->getLoc()) << "kept here";
        }
        if (v == Private || v == ReadOnly || v == Kept) continue;
        if (v == Shared)
            d << "other threads' code " << (otherWrites ? "writes" : "reads") << " it";
        llvm::stable_sort(seen, [](auto &a, auto &b) {
            return (a.second->touch & kWrite) > (b.second->touch & kWrite);
        });
        for (unsigned i = 0; i < seen.size() && i < show; ++i) {
            auto &[f, a] = seen[i];
            const std::string e = entryName(others[f].front());
            auto &n = d.attachNote(a->firstWrite ? a->firstWrite->getLoc() : a->first->getLoc());
            n << ((a->touch & kWrite) ? "written" : "read") << " by " << shortName(f);
            if (e != shortName(f)) n << ", reached from " << e;
            if (others[f].size() > 1) n << " and " << others[f].size() - 1 << " more";
        }
        if (seen.size() > show) d.attachNote(at->getLoc()) << "and by " << seen.size() - show << " more functions";
    }
    auto d = start.emitRemark() << "wtc: path: from " << shortName(start) << ", " << path.size()
                                << " functions: " << count[Private] << " fields no other thread's code names, "
                                << count[ReadOnly] << " it only reads, " << count[Main] << " only main's thread names, "
                                << count[Shared] << " shared, " << count[Kept] << " whose address is kept";
    if (mine.empty()) d.attachNote(start.getLoc()) << "nothing here calls it";
    for (Operation *e : mine) d.attachNote(e->getLoc()) << "runs on the thread of " << entryName(e);
    // A class of values: whether one object of it is shared, its fields do
    // not say. Where both sides reach one by reference, it may be.
    llvm::SmallVector<StringRef> apart, maybe;
    for (StringRef cls : valuesOnPath.keys()) {
        unsigned here = kNone, there = kNone;
        for (auto &[f, t] : byReference[cls]) {
            if (path.contains(f)) here |= t;
            if (others.count(f)) there |= t;
        }
        const bool may = (here && there && ((here | there) & kWrite));
        (may ? maybe : apart).push_back(cls);
    }
    auto list = [&](llvm::SmallVectorImpl<StringRef> &l, const char *what) {
        if (l.empty()) return;
        llvm::sort(l);
        auto &n = d.attachNote(start.getLoc()) << what;
        llvm::interleaveComma(l, n);
    };
    list(apart, "copied as values, not followed by field: ");
    list(maybe, "copied as values, not followed by field, and other threads' code reaches some by reference; look for "
                "one object both share: ");
}

}  // namespace

namespace mlir::wtc {
void registerWTCPathReportPass() { PassRegistration<PathReportPass>(); }
}  // namespace mlir::wtc
