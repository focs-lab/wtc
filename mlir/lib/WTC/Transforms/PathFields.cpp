#include "WTC/Transforms/PathFields.h"

#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/Utils.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"

#include "mlir/IR/SymbolTable.h"

#include "llvm/Demangle/Demangle.h"

namespace mlir::wtc {

std::string demangledName(cir::FuncOp f) { return llvm::demangle(mangledName(f.getSymName())); }

// A function's name without its last parameter list, for a remark:
// "f(int)::$_0::operator()" for a lambda's call.
std::string plainName(cir::FuncOp f) {
    const std::string n = demangledName(f);
    const size_t close = n.rfind(')');
    if (close == std::string::npos || StringRef(n).substr(close + 1).contains("::")) return n;
    unsigned depth = 0;
    for (size_t i = close + 1; i-- > 0;) {
        if (n[i] == ')') ++depth;
        if (n[i] == '(' && --depth == 0) return n.substr(0, i);
    }
    return n;
}

bool isReservedName(StringRef name) {
    // A name of the implementation's own, too: __pthread_mutex_s, _Guard.
    return name.starts_with("std::") || name.starts_with("_");
}

bool isSystemFunction(cir::FuncOp f) {
    StringRef n = f.getSymName();
    if (!n.consume_front("_Z")) return n.starts_with("_");
    if (n.consume_front("N")) n.consume_front("K");
    return n.starts_with("St") || n.starts_with("Sa") || n.starts_with("Ss") || n.starts_with("Sb") ||
           n.starts_with("9__gnu_cxx");
}

// Calls, direct and virtual, among the functions that may run at all.
void PathFields::graph() {
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> refers;
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 2>> takes;
    llvm::DenseSet<Operation *> alive;
    llvm::SmallVector<Operation *> work, tables;
    auto mark = [&](Operation *o) {
        if (isa_and_nonnull<cir::FuncOp>(o) && alive.insert(o).second) work.push_back(o);
    };
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &use : *uses) {
            auto to = throughAliases(module, symbolIn<cir::FuncOp>(module, use.getSymbolRef().getRootReference()));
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
    virtuals = std::make_unique<VirtualCallees>(module);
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
            auto g = throughAliases(module, symbolIn<cir::FuncOp>(module, gg.getName()));
            if (!g) return;
            for (Operation *u : gg.getResult().getUsers()) {
                if (auto st = dyn_cast<cir::StoreOp>(u); st && goesOut.contains(record(st.getAddr()))) handedOut.insert(g);
                auto call = dyn_cast<cir::CallOp>(u);
                cir::FuncOp to = call ? lookupCallee(call) : cir::FuncOp();
                if (to && to.getBody().empty()) handedOut.insert(g);
            }
        });
        f.walk([&](cir::CallOp call) {
            for (cir::FuncOp g : targets(call)) {
                callees[f].insert(g);
                called.insert(g);
            }
        });
        // What is thrown is destroyed where it is caught, or, kept, later
        // and by any thread: it stays an entry point of its own too.
        f.walk([&](cir::ThrowOp t) {
            auto dtor = t.getDtorAttr();
            auto g = dtor ? throughAliases(module, symbolIn<cir::FuncOp>(module, dtor.getValue())) : cir::FuncOp();
            if (g && !g.getBody().empty()) callees[f].insert(g);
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
std::string PathFields::entryName(Operation *e) const {
    llvm::SetVector<Operation *> near;
    near.insert(e);
    for (unsigned i = 0; i < near.size() && i < 64; ++i) {
        const std::string n = plainName(cast<cir::FuncOp>(near[i]));
        // A library template's name begins with what it returns.
        if (!isReservedName(n) && !StringRef(n).contains(" std::") && !StringRef(n).contains("&std::")) return n;
        for (Operation *g : callees.lookup(near[i])) near.insert(g);
    }
    return plainName(cast<cir::FuncOp>(e));
}

llvm::DenseSet<Operation *> PathFields::from(Operation *f) const {
    llvm::DenseSet<Operation *> in{f};
    llvm::SmallVector<Operation *> work{f};
    while (!work.empty())
        for (Operation *g : callees.lookup(work.pop_back_val()))
            if (in.insert(g).second) work.push_back(g);
    return in;
}

// What is done through an address: read, written, or, handed to a function,
// what the function's kind allows it; and the operations that do it.
void PathFields::follow(Value addr, Access &a, unsigned depth) {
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
            const std::string n = g ? demangledName(g) : "";
            const bool reads = use.getOperandNumber() == firstRealOperand(call) && StringRef(n).ends_with(" const");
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
void PathFields::values() {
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
        const std::string n = demangledName(f);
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

void PathFields::accesses(cir::FuncOp f) {
    const std::string own = plainName(f);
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
        return !isReservedName(n) && !n.starts_with("anon") && !copied.contains(n);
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
            if (isReservedName(n) || StringRef(n).starts_with("guard variable")) return;
            note({"", n}, gg.getResult(), ~0u);
            return;
        }
        auto gm = dyn_cast<cir::GetMemberOp>(op);
        if (!gm) return;
        auto r = dyn_cast<cir::RecordType>(cast<cir::PointerType>(gm.getAddr().getType()).getPointee());
        if (!r || !r.getName() || r.isUnion()) return;
        const StringRef cls = r.getName().getValue();
        if (isReservedName(cls) || cls.starts_with("anon")) return;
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

llvm::SmallVector<cir::FuncOp, 4> PathFields::targets(cir::CallOp call) {
    llvm::SmallVector<cir::FuncOp, 4> out;
    auto add = [&](cir::FuncOp g) {
        if (g && !g.getBody().empty()) out.push_back(g);
    };
    add(lookupCallee(call));
    if (!call.isIndirect()) return out;
    if (VirtualCallees::isVirtual(call)) {
        for (cir::FuncOp g : virtuals->visibleTargets(call)) add(g);
    } else if (auto pt = dyn_cast<cir::PointerType>(call->getOperand(0).getType())) {
        for (cir::FuncOp g : byType.lookup(pt.getPointee())) add(g);
    }
    return out;
}

// std::thread a(eat), b(look) with two functions of one type run one
// function of the library's, which calls what it was handed: by type, both.
// Taken for one entry point the two threads would be one, so where several
// may be handed to it each is an entry point in its place.
llvm::SmallVector<Operation *> PathFields::startedBy(Operation *e) {
    if (!isSystemFunction(cast<cir::FuncOp>(e))) return {e};
    llvm::SetVector<Operation *> handed, through;
    through.insert(e);
    bool own = false;  // it also calls the program's code by name
    for (unsigned i = 0; i < through.size(); ++i)
        through[i]->walk([&](cir::CallOp call) {
            const bool byType = call.isIndirect() && !VirtualCallees::isVirtual(call);
            for (cir::FuncOp g : targets(call)) {
                if (byType) handed.insert(g);
                else if (isSystemFunction(g)) through.insert(g);
                else own = true;
            }
        });
    if (handed.size() < 2) return {e};
    llvm::SmallVector<Operation *> out(handed.begin(), handed.end());
    if (own) out.push_back(e);
    return out;
}

llvm::ArrayRef<Operation *> PathFields::entries() {
    if (!entryPoints.empty()) return entryPoints.getArrayRef();
    for (cir::FuncOp e : live)
        if (!called.contains(e) || handedOut.contains(e) || e.getSymName() == "main")
            for (Operation *f : startedBy(e)) entryPoints.insert(f);
    return entryPoints.getArrayRef();
}

PathFields::PathFields(ModuleOp module) : module(module) {
    graph();
    reachesStart = callersOf(starting, callees);
    values();
    for (cir::FuncOp f : live) accesses(f);
}

}  // namespace mlir::wtc
