#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/ThreadInstances.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCAttrs.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Demangle/Demangle.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

using namespace mlir;
using namespace mlir::wtc;

// Does the consumer of a queue only borrow what it pops?
//
// The shim's try_pop returns a shared_ptr. An implementation that holds the
// elements inline in the ring (topology::spsc_inline) hands the element out
// in place, through a shared_ptr that owns nothing, and destroys it at the
// consumer's next pop. That is only correct if the program never notices
// the difference, which is what this pass proves for every pop of a queue
// already proved spsc, or proved spsc when the loops that start its threads
// run at most once (Utils.h, spscWhenLoopsRunOnce). For each pop, whose
// shared_ptr the compiler builds in a stack slot (the hidden return slot of
// try_pop):
//
//   (a) the slot is used only by the pop, its lifetime markers, and members
//       of shared_ptr that neither copy nor share it: operator bool, get,
//       operator*, operator->, comparison with nullptr, the destructor.
//       Anything else -- a copy, a move, reset, use_count, passing it on --
//       could keep the element alive or observe that nothing owns it.
//   (b) a pointer into the element, from get, * or ->, is only read
//       through, written through, stepped into a member or element,
//       compared, kept in a local slot whose address goes nowhere, pushed
//       on to a queue (which copies it), or passed to a function with a body
//       that treats its parameter the same way.
//       It is never stored anywhere else, returned, or turned into an
//       integer, so nothing can reach the element after the slot is gone.
//   (c) while the slot lives, nothing in its scope pops the same queue: no
//       other pop that may act on it -- its own, one of several queues it
//       is among, or one of its type the analysis could not place -- and no
//       call that may reach one. The queue's destructor, and freeing the
//       memory it is in, end the borrow as a pop does: the element is in
//       the queue's own ring.
//
// The slot is a local of the scope that holds it, so the scope ends, and
// with it the borrow, before any later pop of the same queue that is not
// inside that scope. A queue is borrowed only if every one of its pops
// passes; the root then gets wtc.borrowed and each pop `borrowed`. A remark
// names the first use that stands in the way otherwise. A pop that may act
// on several queues (a helper every stage calls with its own) is one of
// each one's pops and is checked for each: what it does with its element
// does not depend on which queue it came from.
//
// Assumes the module is the program, as the ownership analysis does (a
// translation unit, or several linked into one by wtc-link): a function
// without a body here cannot pop a queue this module defines, or destroy
// it, but may run a function of the module's that does.

namespace {

enum class SharedPtrMember { None, Bool, Get, Deref, Arrow, Dtor, CompareNull };

// What a call into the standard library's shared_ptr is, by its demangled
// name rather than its mangling, which differs between libstdc++ and libc++
// and between versions of each (inline namespaces, ABI tags).
SharedPtrMember classifySharedPtrCall(cir::FuncOp f) {
    if (!f) return SharedPtrMember::None;
    const std::string mangled = f.getSymName().str();
    llvm::ItaniumPartialDemangler d;
    if (d.partialDemangle(mangled.c_str())) return SharedPtrMember::None;
    auto take = [](char *s) {
        std::string r = s ? s : "";
        std::free(s);
        return r;
    };
    std::string ctx = take(d.getFunctionDeclContextName(nullptr, nullptr));
    std::string base = take(d.getFunctionBaseName(nullptr, nullptr));
    std::string params = take(d.getFunctionParameters(nullptr, nullptr));
    if (auto lt = ctx.find('<'); lt != std::string::npos) ctx.resize(lt);
    if (auto br = base.find('['); br != std::string::npos) base.resize(br);  // [abi:...]
    if (auto lt = base.find('<'); lt != std::string::npos && base.rfind("operator", 0) != 0)
        base.resize(lt);

    const bool sharedPtr = ctx == "std::shared_ptr" || ctx == "std::__1::shared_ptr";
    const bool member = sharedPtr || ctx == "std::__shared_ptr" || ctx == "std::__shared_ptr_access";
    if (member) {
        if (d.isCtorOrDtor() && !base.empty() && base[0] == '~') return SharedPtrMember::Dtor;
        if (base == "operator bool") return SharedPtrMember::Bool;
        if (base == "get") return SharedPtrMember::Get;
        if (base == "operator*") return SharedPtrMember::Deref;
        if (base == "operator->") return SharedPtrMember::Arrow;
        return SharedPtrMember::None;
    }
    if ((ctx == "std" || ctx == "std::__1") && (base == "operator==" || base == "operator!=") &&
        params.find("shared_ptr") != std::string::npos &&
        (params.find("decltype(nullptr)") != std::string::npos ||
         params.find("nullptr_t") != std::string::npos))
        return SharedPtrMember::CompareNull;
    return SharedPtrMember::None;
}

struct Refusal {
    Operation *at;
    std::string why;
};

std::string calleeName(cir::CallOp call) {
    cir::FuncOp f = lookupCallee(call);
    if (!f) return "an indirect callee";
    return llvm::demangle(f.getSymName().str());
}

class BorrowChecker {
public:
    explicit BorrowChecker(ModuleOp module) : module(module) {}

    std::optional<Refusal> checkPop(QueuePopOp pop, int64_t id, Type queueType);

private:
    ModuleOp module;
    // (function, parameter) -> does that function only borrow through it?
    // Seeded optimistically on entry, so recursion through the same
    // parameter adds nothing; every other use is still checked.
    llvm::DenseMap<std::pair<Operation *, unsigned>, bool> paramMemo;
    // function -> may it (transitively) pop the queue being checked?
    llvm::DenseMap<Operation *, bool> popMemo;
    int64_t curId = -1;
    Type curType;

    std::optional<Refusal> checkSlotUses(Value v, QueuePopOp pop);
    std::optional<Refusal> checkPointer(Value p, unsigned depth);
    bool paramOnlyBorrows(cir::FuncOp f, unsigned idx, unsigned depth);
    bool popsSameQueue(QueuePopOp other) const;
    bool mayPop(cir::FuncOp f);
    bool mayPop(cir::CallOp call);
    // The functions with a body here that a call may run, added to `bodies`;
    // false when it may run anything.
    bool runs(cir::CallOp call, llvm::SetVector<Operation *> &bodies);
    // The functions code out of sight may run: those whose address goes
    // anywhere but to the start of a thread, and those it may call by name.
    std::optional<std::vector<cir::FuncOp>> taken;
    static bool calledElsewhere(cir::FuncOp f);
    static bool streamCalls(cir::FuncOp f);
    // The destructors of what the module throws.
    std::optional<std::vector<cir::FuncOp>> thrown;
    void endsCatch(Operation *op, llvm::SetVector<Operation *> &bodies);
    RuntimeFiles runtime;
    bool holdsQueue(Type t, bool throughPointers) const;
    bool destroysQueue(cir::CallOp call);
    bool endsQuietly(Value sharedPtr);
    llvm::DenseMap<Type, bool> endMemo;   // by the pointer to the element
    std::optional<Refusal> checkScope(Region *scope, QueuePopOp pop);
    // Destruction of the queue on another thread than the pop's.
    std::optional<Refusal> checkOtherThreads(QueuePopOp pop);
    bool joins(cir::FuncOp f);
    // Whether a join comes before the operation in its function, and one
    // after it.
    std::pair<bool, bool> joinsAround(Operation *op);
    bool joinFollows(cir::FuncOp f);
    bool afterJoin(Operation *op);
    // Where the queue is given to be destroyed at the program's end, if a
    // thread may still run then.
    Operation *destroyedAtExit();
    llvm::DenseMap<Operation *, bool> afterJoinMemo, joinsMemo, joinFollowsMemo;
    // What the threads a program starts may run, and who calls what.
    void readThreads();
    std::optional<llvm::DenseSet<Operation *>> onThreads;
    llvm::DenseSet<Operation *> named;   // by anything but a call
    llvm::DenseMap<Operation *, llvm::SmallVector<cir::CallOp>> callers;
    // Whether the program starts a thread and keeps no handle to join it by.
    bool forgetsAThread();
    bool letGo = false;   // whether the program detaches a thread, or forgets one
};

bool BorrowChecker::popsSameQueue(QueuePopOp other) const {
    if (auto id = other.getQueueIdAttr()) return id.getInt() == curId;
    if (auto ids = other->getAttrOfType<DenseI64ArrayAttr>(kQueueIdsAttrName))
        return llvm::is_contained(ids.asArrayRef(), curId);
    // A pop the analysis could not place names no queue; it may act on
    // this one if it acts on a queue of the same type.
    auto qt = dyn_cast<QueueType>(other.getQueue().getType());
    return !qt || qt.getElementType() == curType;
}

// Whether an object of this type holds a queue of the checked type, by
// value, or also behind pointers.
bool BorrowChecker::holdsQueue(Type t, bool throughPointers) const {
    llvm::DenseSet<Type> seen;
    llvm::SmallVector<Type, 8> work{t};
    while (!work.empty()) {
        Type ty = work.pop_back_val();
        if (!ty || !seen.insert(ty).second) continue;
        if (ty == curType) return true;
        if (auto a = dyn_cast<cir::ArrayType>(ty)) work.push_back(a.getElementType());
        else if (auto p = dyn_cast<cir::PointerType>(ty)) { if (throughPointers) work.push_back(p.getPointee()); }
        else if (auto r = dyn_cast<cir::RecordType>(ty); r && !r.isIncomplete()) llvm::append_range(work, r.getMembers());
    }
    return false;
}

// Whether the call destroys a queue that may be the checked one, or an
// object holding it, or frees the memory it is in: its destructor, a
// destructor with no body here, or free and operator delete on such a
// pointer. A destructor with a body is entered by mayPop.
bool BorrowChecker::destroysQueue(cir::CallOp call) {
    cir::FuncOp f = lookupCallee(call);
    if (!f || call.getNumOperands() == 0) return false;
    const llvm::StringRef n = f.getSymName();
    const bool frees = n == "free" || n.starts_with("_ZdlPv") || n.starts_with("_ZdaPv");
    if (!frees && !f.isCxxDestructor()) return false;
    // A destructor says what it destroys, whatever the handle was kept as.
    auto named = dyn_cast<cir::PointerType>(call.getOperand(0).getType());
    Value v = traceToRoot(call.getOperand(0));
    while (auto c = v.getDefiningOp<cir::CastOp>()) v = traceToRoot(c.getSrc());
    // Another queue, by name: a global's or a slot's own number.
    if (Operation *def = v.getDefiningOp()) {
        Operation *root = def;
        if (auto gg = dyn_cast<cir::GetGlobalOp>(def)) root = module.lookupSymbol(gg.getName());
        if (auto id = root ? root->getAttrOfType<IntegerAttr>(kQueueIdAttrName) : IntegerAttr();
            id && isa<cir::GlobalOp, cir::AllocaOp>(root) && id.getInt() != curId)
            return false;
    }
    if (!frees)
        return named && (named.getPointee() == curType ||
                         (f.getBody().empty() && holdsQueue(named.getPointee(), false)));
    // Memory of no type in sight, a void * handed in, may be the queue's,
    // unless the runtime or a library frees it, which free their own, or a
    // new-expression does whose constructor threw.
    auto p = dyn_cast<cir::PointerType>(v.getType());
    if (auto made = v.getDefiningOp<cir::CallOp>(); made && isAllocator(lookupCallee(made)))
        if (auto scope = call->getParentOfType<cir::CleanupScopeOp>();
            scope && scope.getCleanupRegion().isAncestor(call->getParentRegion()))
            return false;
    if (!p || isa<cir::VoidType>(p.getPointee()))
        return !systemCode(call.getLoc()) && !runtime.contains(call->getParentOfType<cir::FuncOp>());
    return holdsQueue(p.getPointee(), false);
}

// Whether a shared_ptr that ends here may be passed over: it is one that a pop
// returned, so nothing runs but the element's destructor, and that pops from
// no queue and destroys none. Any other runs whatever it was given.
bool BorrowChecker::endsQuietly(Value sharedPtr) {
    while (auto up = sharedPtr.getDefiningOp<cir::BaseClassAddrOp>()) sharedPtr = up.getDerivedAddr();
    auto slot = sharedPtr.getDefiningOp<cir::AllocaOp>();
    if (!slot || llvm::none_of(slot->getUsers(), llvm::IsaPred<QueuePopOp>)) return false;
    // The pointer to the element is the first thing in it.
    Type t = slot.getAllocaType();
    for (auto r = dyn_cast<cir::RecordType>(t); r && !r.isIncomplete() && !r.getMembers().empty(); r = dyn_cast<cir::RecordType>(t))
        t = r.getMembers()[0];
    auto element = dyn_cast<cir::PointerType>(t);
    if (!element) return false;
    if (!endMemo.count(element))
        endMemo[element] = llvm::none_of(module.getOps<cir::FuncOp>(), [&](cir::FuncOp f) {
            if (!f.isCxxDestructor() || f.getFunctionType().getNumInputs() == 0 || f.getFunctionType().getInput(0) != element) return false;
            return f.getBody().empty() || mayPop(f);
        });
    return endMemo[element];
}

bool BorrowChecker::runs(cir::CallOp call, llvm::SetVector<Operation *> &bodies) {
    auto enter = [&](cir::FuncOp f) {
        if (f && !f.getBody().empty()) bodies.insert(f.getOperation());
    };
    cir::FuncOp callee = lookupCallee(call);
    if (callee && !callee.getBody().empty()) {
        enter(callee);
        return true;
    }
    // The runtime calls the system, and through a pointer functions of its
    // own.
    if (runtime.contains(call->getParentOfType<cir::FuncOp>())) return true;
    if (!callee) {
        auto targets = indirectCallees(call);
        for (cir::FuncOp t : targets) enter(t);
        return !targets.empty();  // could be anything
    }
    // Another stack goes on here, with whatever is on it.
    if (callee.getSymName() == "swapcontext" || callee.getSymName() == "setcontext") return false;
    // A function of a library, or of another file. Those the library models
    // know run nothing of this module's, or the one function they are
    // handed for it (pthread_create, atexit). Any other -- qsort, raise, a
    // function nobody knows -- may run a function of the program's whose
    // address is taken.
    const LibModel m = libraryModel(callee);
    if (m.kind == Lib::ThreadStart) {
        for (cir::FuncOp f : module.getOps<cir::FuncOp>())
            if (f.getSymName().ends_with("6_M_runEv")) enter(f);
        return true;
    }
    // A stream calls the program's own buffer and facets.
    const bool stream = m.kind == Lib::Insert ||
                        llvm::any_of(llvm::ArrayRef<llvm::StringRef>{"_ZNSo", "_ZNSi", "_ZNSt9basic_ios",
                                                                     "_ZSt16__ostream_insert"},
                                     [&](llvm::StringRef p) { return callee.getSymName().starts_with(p); });
    const bool callback = m.kind == Lib::Callback;
    if (callback) {
        cir::FuncOp handed = m.fn < call.getNumOperands() ? resolveFunctionOperand(traceToRoot(call.getOperand(m.fn)))
                                                          : cir::FuncOp();
        if (handed && !handed.getBody().empty()) {
            enter(handed);
            return true;
        }
    } else if (!stream && (m.kind != Lib::Unknown || systemCode(call.getLoc()))) {
        return true;  // what a library's own code calls, it hands no function
    }
    if (!taken) {
        taken.emplace();
        auto all = [](cir::FuncOp) { return true; };
        ThreadInstanceWalk walk(module, all);
        for (cir::FuncOp f : module.getOps<cir::FuncOp>())
            if (!f.getBody().empty() && getSemanticKind(f) == SemanticOpKind::Unknown && !runtime.contains(f) &&
                (walk.isAddressTaken(f) || calledElsewhere(f)))
                taken->push_back(f);
    }
    // A callback nobody can name, std::call_once's, is a library's own
    // function that runs the program's.
    for (cir::FuncOp f : *taken)
        if (stream ? streamCalls(f) : callback || !systemCode(f.getLoc())) enter(f);
    return true;
}

bool BorrowChecker::calledElsewhere(cir::FuncOp f) {
    // Another file may call it by name. A constructor or destructor it can
    // call only on an object it has, and one that holds the queue escapes.
    return f->hasAttr(kCalledElsewhereAttrName) && !f.isCxxConstructor() && !f.isCxxDestructor();
}

bool BorrowChecker::streamCalls(cir::FuncOp f) {
    // The virtual functions of std::basic_streambuf and of the facets.
    static const llvm::StringSet<> names = {"overflow", "underflow", "uflow", "xsputn", "xsgetn", "sync", "seekoff",
                                            "seekpos", "setbuf", "showmanyc", "pbackfail", "imbue"};
    llvm::ItaniumPartialDemangler d;
    const std::string mangled = f.getSymName().str();
    if (systemCode(f.getLoc()) || d.partialDemangle(mangled.c_str())) return false;
    char *base = d.getFunctionBaseName(nullptr, nullptr);
    const std::string name = base ? base : "";
    std::free(base);
    return names.contains(name) || llvm::StringRef(name).starts_with("do_");
}

void BorrowChecker::endsCatch(Operation *op, llvm::SetVector<Operation *> &bodies) {
    // The end of a catch destroys what was thrown, there or in a function
    // called from here.
    if (!isa<cir::TryOp>(op)) return;
    if (!thrown) {
        thrown.emplace();
        module.walk([&](cir::ThrowOp t) {
            if (auto dtor = t->getAttrOfType<FlatSymbolRefAttr>("dtor"))
                if (cir::FuncOp f = throughAliases(module, module.lookupSymbol<cir::FuncOp>(dtor.getValue())))
                    if (!f.getBody().empty()) thrown->push_back(f);
        });
    }
    for (cir::FuncOp f : *thrown) bodies.insert(f.getOperation());
}

bool BorrowChecker::mayPop(cir::CallOp call) {
    llvm::SetVector<Operation *> bodies;
    if (!runs(call, bodies)) return true;
    return llvm::any_of(bodies, [&](Operation *f) { return mayPop(cast<cir::FuncOp>(f)); });
}

bool BorrowChecker::mayPop(cir::FuncOp f) {
    if (auto it = popMemo.find(f); it != popMemo.end()) return it->second;
    // Everything the function may run, itself included, looked at once.
    llvm::SetVector<Operation *> bodies;
    bodies.insert(f.getOperation());
    bool result = false;
    for (size_t i = 0; i < bodies.size() && !result; ++i)
        bodies[i]->walk([&](Operation *op) {
            if (auto pop = dyn_cast<QueuePopOp>(op)) result |= popsSameQueue(pop);
            else if (auto call = dyn_cast<cir::CallOp>(op)) result |= destroysQueue(call) || !runs(call, bodies);
            else endsCatch(op, bodies);
            return result ? WalkResult::interrupt() : WalkResult::advance();
        });
    return popMemo[f] = result;
}

std::optional<Refusal> BorrowChecker::checkScope(Region *scope, QueuePopOp pop) {
    std::optional<Refusal> out;
    scope->walk([&](Operation *op) {
        if (out) return WalkResult::interrupt();
        if (auto other = dyn_cast<QueuePopOp>(op)) {
            if (other != pop && popsSameQueue(other))
                out = Refusal{op, "the same queue is popped again while the element is borrowed"};
        } else if (isa<cir::TryOp>(op)) {
            llvm::SetVector<Operation *> bodies;
            endsCatch(op, bodies);
            if (llvm::any_of(bodies, [&](Operation *f) { return mayPop(cast<cir::FuncOp>(f)); }))
                out = Refusal{op, "the end of a catch may destroy the queue while the element is borrowed"};
        } else if (auto call = dyn_cast<cir::CallOp>(op)) {
            // The cleanup of a scope the pop is in runs after the slot's
            // own, which is nested inside it: the borrow is over.
            for (Operation *p = op->getParentOp(); p; p = p->getParentOp())
                if (auto c = dyn_cast<cir::CleanupScopeOp>(p);
                    c && c.getBodyRegion().isAncestor(pop->getParentRegion()) &&
                    c.getCleanupRegion().isAncestor(op->getParentRegion()))
                    return WalkResult::advance();
            cir::FuncOp callee = lookupCallee(call);
            const SharedPtrMember member = callee ? classifySharedPtrCall(callee) : SharedPtrMember::None;
            if (member != SharedPtrMember::None && (member != SharedPtrMember::Dtor || endsQuietly(call.getOperand(0))))
                return WalkResult::advance();
            if (destroysQueue(call)) {
                out = Refusal{op, "the queue may be destroyed while the element is borrowed"};
                return WalkResult::interrupt();
            }
            if (mayPop(call))
                out = Refusal{op, "a call to " + calleeName(call) +
                                      " may pop the same queue while the element is borrowed"};
        }
        return out ? WalkResult::interrupt() : WalkResult::advance();
    });
    return out;
}

bool BorrowChecker::joins(cir::FuncOp f) {
    if (!f) return false;
    const llvm::StringRef n = f.getSymName();
    if (n == "pthread_join" || n == "thrd_join" || n.ends_with("4joinEv")) return true;
    if (f.getBody().empty()) return false;
    auto [it, fresh] = joinsMemo.try_emplace(f, false);
    if (!fresh) return it->second;
    const bool found = f.walk([&](cir::CallOp c) {
                            return joins(lookupCallee(c)) ? WalkResult::interrupt() : WalkResult::advance();
                        }).wasInterrupted();
    return joinsMemo[f] = found;
}

std::pair<bool, bool> BorrowChecker::joinsAround(Operation *op) {
    auto f = op->getParentOfType<cir::FuncOp>();
    bool first = false, later = false;
    f.walk([&](cir::CallOp j) {
        if (j.getOperation() == op || !joins(lookupCallee(j))) return;
        bool before = false;
        for (Operation *p = op; p && p != f.getOperation(); p = p->getParentOp()) {
            Operation *q = p->getBlock()->findAncestorOpInBlock(*j);
            if (!q) continue;
            auto scope = dyn_cast<cir::CleanupScopeOp>(p);
            before = q != p ? q->isBeforeInBlock(p)
                            : scope && scope.getBodyRegion().isAncestor(j->getParentRegion()) &&
                                  scope.getCleanupRegion().isAncestor(op->getParentRegion());
            // The next round of a loop around both.
            for (Operation *l = p->getParentOp(); before && l && l != f.getOperation(); l = l->getParentOp())
                if (isa<cir::LoopOpInterface>(l)) later = true;
            break;
        }
        (before ? first : later) = true;
    });
    return {first, later};
}

bool BorrowChecker::joinFollows(cir::FuncOp f) {
    auto [it, fresh] = joinFollowsMemo.try_emplace(f, false);
    if (!fresh) return it->second;
    // Called from out of sight: any join but its own may follow.
    bool follows = false;
    if (named.contains(f)) {
        llvm::SetVector<Operation *> own;
        own.insert(f);
        for (size_t i = 0; i < own.size(); ++i)
            own[i]->walk([&](cir::CallOp c) {
                if (cir::FuncOp g = lookupCallee(c)) own.insert(g);
            });
        module.walk([&](cir::CallOp c) {
            cir::FuncOp g = lookupCallee(c);
            if (g && g.getBody().empty() && joins(g) && !own.contains(c->getParentOfType<cir::FuncOp>()))
                follows = true;
        });
    }
    for (cir::CallOp c : callers[f.getOperation()]) {
        if (follows) break;
        auto in = c->getParentOfType<cir::FuncOp>();
        follows = in && in != f && (joinsAround(c).second || joinFollows(in));
    }
    return joinFollowsMemo[f] = follows;
}

bool BorrowChecker::afterJoin(Operation *op) {
    auto f = op->getParentOfType<cir::FuncOp>();
    if (!f) return true;   // a global's destructor, when main has returned
    // A thread still running when the queue goes is joined later: so where a
    // join comes first, none may follow, there or in a caller.
    auto [first, later] = joinsAround(op);
    if (first) return !later && !joinFollows(f);
    auto [it, fresh] = afterJoinMemo.try_emplace(f, false);
    if (!fresh) return it->second;
    const auto &from = callers[f.getOperation()];
    const bool all = !named.contains(f) && !from.empty() &&
                     llvm::all_of(from, [&](cir::CallOp c) { return afterJoin(c); });
    return afterJoinMemo[f] = all;
}

// The place a thread's handle is kept in: a slot or a global, or a member of
// a class, whichever object's. Null where it is not seen.
static std::pair<Operation *, std::pair<Type, unsigned>> handlePlace(Value v) {
    for (unsigned i = 0; i < 12 && v; ++i) {
        Operation *d = v.getDefiningOp();
        if (!d) return {};
        if (isa<cir::AllocaOp>(d)) return {d, {}};
        if (auto gg = dyn_cast<cir::GetGlobalOp>(d)) return {SymbolTable::lookupNearestSymbolFrom(gg, gg.getNameAttr()), {}};
        if (auto gm = dyn_cast<cir::GetMemberOp>(d))
            return {nullptr, {cast<cir::PointerType>(gm.getAddr().getType()).getPointee(), static_cast<unsigned>(gm.getIndex())}};
        if (!isa<cir::CastOp, cir::GetElementOp, cir::PtrStrideOp>(d)) return {};
        v = d->getOperand(0);
    }
    return {};
}

// A pthread_t that nothing reads after pthread_create wrote it joins nobody,
// nor does any where the program has no pthread_join. A std::thread that is
// destroyed was joined or detached, or the program ended there; one made by
// `new` may never be: something must join through a pointer.
bool BorrowChecker::forgetsAThread() {
    llvm::SmallVector<cir::CallOp> starts;
    bool joinsHandle = false, joinsPointer = false, madeByNew = false;
    module.walk([&](cir::CallOp c) {
        cir::FuncOp f = lookupCallee(c);
        if (!f) return;
        const llvm::StringRef n = f.getSymName();
        if (n == "pthread_create" || n == "thrd_create") starts.push_back(c);
        joinsHandle |= n == "pthread_join" || n == "thrd_join" || n == "pthread_timedjoin_np" || n == "pthread_tryjoin_np";
        if (n == "_ZNSt6thread4joinEv" && c.getNumOperands())
            joinsPointer |= !traceToRoot(c.getOperand(0)).getDefiningOp<cir::AllocaOp>() ||
                            isa<cir::PointerType>(cast<cir::PointerType>(traceToRoot(c.getOperand(0)).getType()).getPointee());
        auto by = c->getParentOfType<cir::FuncOp>();
        if (by && !by.getSymName().starts_with("_ZNSt") && !by.getSymName().starts_with("_ZSt") && n.starts_with("_ZNSt6threadC") &&
            c.getNumOperands()) {
            Value at = c.getOperand(0);
            while (auto cast = at.getDefiningOp<cir::CastOp>()) at = cast.getSrc();
            if (auto ld = at.getDefiningOp<cir::LoadOp>())
                for (Operation *u : ld.getAddr().getUsers())
                    if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == ld.getAddr()) {
                        at = st.getValue();
                        while (auto cast = at.getDefiningOp<cir::CastOp>()) at = cast.getSrc();
                    }
            auto made = at.getDefiningOp<cir::CallOp>();
            cir::FuncOp maker = made ? lookupCallee(made) : cir::FuncOp();
            madeByNew |= maker && maker.getSymName().starts_with("_Znw");
        }
    });
    if (madeByNew && !joinsPointer) return true;
    if (starts.empty()) return false;
    if (!joinsHandle) return true;
    // Read somewhere, or handed on: it may be joined there.
    llvm::DenseSet<Operation *> readPlaces;
    llvm::DenseSet<std::pair<Type, unsigned>> readMembers;
    module.walk([&](Operation *op) {
        auto note = [&](Value v) {
            const auto [place, member] = handlePlace(v);
            if (place) readPlaces.insert(place);
            if (member.first) readMembers.insert(member);
        };
        if (auto ld = dyn_cast<cir::LoadOp>(op)) return note(ld.getAddr());
        if (auto cp = dyn_cast<cir::CopyOp>(op)) return note(cp.getSrc());
        if (auto st = dyn_cast<cir::StoreOp>(op)) return note(st.getValue());
        if (auto c = dyn_cast<cir::CallOp>(op); c && !llvm::is_contained(starts, c))
            for (Value v : c.getArgOperands()) note(v);
    });
    return llvm::any_of(starts, [&](cir::CallOp c) {
        const auto [place, member] = handlePlace(c.getOperand(0));
        if (place) return !readPlaces.contains(place);
        return member.first && !readMembers.contains(member);
    });
}

void BorrowChecker::readThreads() {
    if (onThreads) return;
    onThreads.emplace();
    llvm::SetVector<Operation *> destructors;
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &u : *uses) {
            auto address = dyn_cast<cir::GetGlobalOp>(u.getUser());
            if (isa<cir::CallOp, cir::FuncOp>(u.getUser()) || (address && address.getResult().use_empty())) continue;
            auto f = throughAliases(module, module.lookupSymbol<cir::FuncOp>(u.getSymbolRef().getRootReference()));
            if (!f) continue;
            named.insert(f);
            if (f.isCxxDestructor() && !address) destructors.insert(f);
        }
    for (cir::FuncOp f : module.getOps<cir::FuncOp>())
        if (calledElsewhere(f)) named.insert(f);
    module.walk([&](cir::CallOp c) {
        cir::FuncOp f = lookupCallee(c);
        if (!f) return;
        callers[f.getOperation()].push_back(c);
        const llvm::StringRef n = f.getSymName();
        letGo |= n == "pthread_detach" || n == "thrd_detach" || n.ends_with("6detachEv") ||
                 n == "pthread_attr_setdetachstate";
    });
    letGo |= forgetsAThread();
    // A virtual destructor is run by who destroys, through its table; one of
    // an object with static storage, whose address the program's end is
    // given, by main's thread.
    llvm::SmallVector<Operation *> work;
    for (Operation *f : named)
        if (!cast<cir::FuncOp>(f).isCxxDestructor()) work.push_back(f);
    while (!work.empty()) {
        Operation *f = work.pop_back_val();
        if (!onThreads->insert(f).second) continue;
        f->walk([&](cir::CallOp c) {
            if (cir::FuncOp g = lookupCallee(c)) work.push_back(g);
            else if (!runtime.contains(cast<cir::FuncOp>(f))) llvm::append_range(work, destructors);
        });
    }
}

// The element is the program's own once it is popped: the consumer may
// acknowledge it and go on reading, and the thread that waits for that
// destroy the queue. Lent, the element goes with it. So a queue is destroyed
// by the function that pops, or on the one thread that is not started, main's,
// if the pop is there too, or after a join and before no other.
std::optional<Refusal> BorrowChecker::checkOtherThreads(QueuePopOp pop) {
    readThreads();
    auto in = pop->getParentOfType<cir::FuncOp>();
    if (!in) return std::nullopt;
    const bool started = onThreads->contains(in);
    std::optional<Refusal> out;
    module.walk([&](cir::CallOp c) {
        cir::FuncOp f = lookupCallee(c);
        if (!f || !f.isCxxDestructor() || !destroysQueue(c)) return WalkResult::advance();
        auto by = c->getParentOfType<cir::FuncOp>();
        if (by == in) return WalkResult::advance();
        if (!by || (!started && !onThreads->contains(by))) return WalkResult::advance();
        if (started && !letGo && afterJoin(c)) return WalkResult::advance();
        // A constructor that throws destroys the members it had built. A
        // thread it had started and kept ends the program there.
        if (auto scope = c->getParentOfType<cir::CleanupScopeOp>();
            scope && scope.getCleanupKind() == cir::CleanupKind::EH && by && by.isCxxConstructor() &&
            scope.getCleanupRegion().isAncestor(c->getParentRegion()))
            return WalkResult::advance();
        out = Refusal{c, "the queue may be destroyed by another thread while the element is borrowed (in " +
                             llvm::demangle(by.getSymName().str()) + ")"};
        return WalkResult::interrupt();
    });
    if (!out && started)
        if (Operation *at = destroyedAtExit())
            out = Refusal{at, "the queue may be destroyed at the program's end while the element is borrowed"};
    return out;
}

Operation *BorrowChecker::destroyedAtExit() {
    // Objects with static storage are destroyed last built first, when main
    // has returned: a thread let go still runs, and so may one that an object
    // built before the queue joins in its destructor.
    bool joinedLater = false;
    Operation *at = nullptr;
    module.walk([&](cir::CallOp c) {
        cir::FuncOp f = lookupCallee(c);
        if (at || !f || f.getSymName() != "__cxa_atexit" || c.getNumOperands() < 2) return;
        auto named = [&](Value v) {
            while (auto cast = v.getDefiningOp<cir::CastOp>()) v = cast.getSrc();
            auto g = traceToRoot(v).getDefiningOp<cir::GetGlobalOp>();
            return g ? module.lookupSymbol(g.getName()) : nullptr;
        };
        Operation *object = named(c.getOperand(1));
        auto id = object ? object->getAttrOfType<IntegerAttr>(kQueueIdAttrName) : IntegerAttr();
        if (id && id.getInt() == curId) {
            if (letGo || joinedLater) at = c;
            return;
        }
        auto dtor = dyn_cast_or_null<cir::FuncOp>(named(c.getOperand(0)));
        joinedLater |= dtor && joins(throughAliases(module, dtor));
    });
    return at;
}

std::optional<Refusal> BorrowChecker::checkSlotUses(Value v, QueuePopOp pop) {
    for (OpOperand &use : v.getUses()) {
        Operation *user = use.getOwner();
        if (user == pop.getOperation()) continue;
        if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) continue;
        if (auto up = dyn_cast<cir::BaseClassAddrOp>(user)) {
            if (auto r = checkSlotUses(up.getResult(), pop)) return r;
            continue;
        }
        if (auto cast = dyn_cast<cir::CastOp>(user); cast && cast.getKind() == cir::CastKind::bitcast) {
            if (auto r = checkSlotUses(cast.getResult(), pop)) return r;
            continue;
        }
        if (auto call = dyn_cast<cir::CallOp>(user)) {
            switch (classifySharedPtrCall(lookupCallee(call))) {
            case SharedPtrMember::Bool:
            case SharedPtrMember::Dtor:
            case SharedPtrMember::CompareNull:
                continue;
            case SharedPtrMember::Get:
            case SharedPtrMember::Deref:
            case SharedPtrMember::Arrow:
                if (call.getNumResults() != 1)
                    return Refusal{user, "an access to the element returns nothing to follow"};
                if (auto r = checkPointer(call.getResult(), 0)) return r;
                continue;
            case SharedPtrMember::None:
                return Refusal{user, "the popped shared_ptr is passed to " + calleeName(call)};
            }
        }
        return Refusal{user, "the popped shared_ptr is used by " +
                                 user->getName().getStringRef().str()};
    }
    return std::nullopt;
}

std::optional<Refusal> BorrowChecker::checkPointer(Value p, unsigned depth) {
    if (depth > 8)
        return Refusal{p.getDefiningOp() ? p.getDefiningOp() : p.getParentBlock()->getParentOp(),
                       "a pointer into the element is followed through too many calls"};
    for (OpOperand &use : p.getUses()) {
        Operation *user = use.getOwner();
        if (isa<cir::LoadOp, cir::CmpOp>(user)) continue;
        if (auto copy = dyn_cast<cir::CopyOp>(user)) {
            (void)copy;  // reading from the element or writing into it
            continue;
        }
        if (auto st = dyn_cast<cir::StoreOp>(user)) {
            if (st.getValue() != p) continue;  // a write into the element
            // The pointer itself is stored. Fine only into a local slot whose
            // address goes nowhere: then every load of it is the pointer again.
            auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            if (!slot || addressEscapes(slot))
                return Refusal{user, "a pointer into the element is stored where it may outlive the borrow"};
            for (Operation *u : slot.getResult().getUsers())
                if (auto ld = dyn_cast<cir::LoadOp>(u))
                    if (auto r = checkPointer(ld.getResult(), depth)) return r;
            continue;
        }
        if (auto m = dyn_cast<cir::GetMemberOp>(user)) {
            if (auto r = checkPointer(m.getResult(), depth)) return r;
            continue;
        }
        if (auto e = dyn_cast<cir::GetElementOp>(user)) {
            if (use.getOperandNumber() != 0)
                return Refusal{user, "a pointer into the element is used as an index"};
            if (auto r = checkPointer(e.getResult(), depth)) return r;
            continue;
        }
        if (auto s = dyn_cast<cir::PtrStrideOp>(user)) {
            if (use.getOperandNumber() != 0)
                return Refusal{user, "a pointer into the element is used as a stride"};
            if (auto r = checkPointer(s.getResult(), depth)) return r;
            continue;
        }
        if (auto c = dyn_cast<cir::CastOp>(user)) {
            if (c.getKind() == cir::CastKind::bitcast || c.getKind() == cir::CastKind::array_to_ptrdecay) {
                if (auto r = checkPointer(c.getResult(), depth)) return r;
                continue;
            }
            if (c.getKind() == cir::CastKind::ptr_to_bool) continue;
            return Refusal{user, "a pointer into the element is converted to an integer"};
        }
        if (auto call = dyn_cast<cir::CallOp>(user)) {
            cir::FuncOp callee = lookupCallee(call);
            if (!callee)
                return Refusal{user, "a pointer into the element is passed to an indirect call"};
            if (callee.getBody().empty())
                return Refusal{user, "a pointer into the element is passed to " + calleeName(call) +
                                         ", whose body is not visible here"};
            if (!paramOnlyBorrows(callee, use.getOperandNumber(), depth + 1))
                return Refusal{user, "a pointer into the element is passed to " + calleeName(call) +
                                         ", which keeps it or passes it on"};
            continue;
        }
        // A push copies the value it is given (decisions/0003), so the
        // element pushed on is read, not kept.
        if (auto push = dyn_cast<QueuePushOp>(user); push && push.getValue() == p) continue;
        if (auto push = dyn_cast<QueuePushDeferredOp>(user); push && push.getValue() == p) continue;
        if (isa<cir::ReturnOp>(user))
            return Refusal{user, "a pointer into the element is returned"};
        return Refusal{user, "a pointer into the element is used by " +
                                 user->getName().getStringRef().str()};
    }
    return std::nullopt;
}

bool BorrowChecker::paramOnlyBorrows(cir::FuncOp f, unsigned idx, unsigned depth) {
    auto key = std::make_pair(f.getOperation(), idx);
    if (auto it = paramMemo.find(key); it != paramMemo.end()) return it->second;
    paramMemo[key] = true;
    Block &entry = f.getBody().front();
    bool ok = idx < entry.getNumArguments() && !checkPointer(entry.getArgument(idx), depth);
    paramMemo[key] = ok;
    return ok;
}

std::optional<Refusal> BorrowChecker::checkPop(QueuePopOp pop, int64_t id, Type queueType) {
    curId = id;
    curType = queueType;
    popMemo.clear();
    endMemo.clear();
    // A transfer moves the element into the program's own object and keeps
    // nothing of the queue's: it borrows nothing, so it stands in the way
    // of nothing.
    if (pop.getTransfer()) return std::nullopt;
    Value out = pop.getOut();
    if (!out) return Refusal{pop, "the popped value is not returned through a slot"};
    auto slot = out.getDefiningOp<cir::AllocaOp>();
    if (!slot) return Refusal{pop, "the popped value is written somewhere other than a local slot"};
    if (!slot->getParentRegion()->isAncestor(pop->getParentRegion()))
        return Refusal{pop, "the pop is outside the scope of its slot"};
    if (auto r = checkSlotUses(slot.getResult(), pop)) return r;
    if (auto r = checkScope(slot->getParentRegion(), pop)) return r;
    return checkOtherThreads(pop);
}

class WTCBorrowAnalysisPass
    : public PassWrapper<WTCBorrowAnalysisPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(WTCBorrowAnalysisPass)

    StringRef getArgument() const final { return "wtc-borrow-analysis"; }
    StringRef getDescription() const final {
        return "Mark the spsc queues whose every pop only borrows its element "
               "(run after --queue-ownership-analysis)";
    }
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<mlir::wtc::WTCDialect>();
        registry.insert<cir::CIRDialect>();
    }

    void runOnOperation() override {
        ModuleOp module = getOperation();
        MLIRContext *ctx = &getContext();

        llvm::DenseMap<int64_t, llvm::SmallVector<QueuePopOp, 4>> popsOf;
        llvm::SmallPtrSet<Type, 4> anonymousPopTypes;
        module.walk([&](QueuePopOp pop) {
            if (auto id = pop.getQueueIdAttr()) popsOf[id.getInt()].push_back(pop);
            else if (auto ids = pop->getAttrOfType<DenseI64ArrayAttr>(kQueueIdsAttrName))
                for (int64_t i : ids.asArrayRef()) popsOf[i].push_back(pop);
            else if (auto qt = dyn_cast<QueueType>(pop.getQueue().getType()))
                anonymousPopTypes.insert(qt.getElementType());
        });

        BorrowChecker checker(module);
        module.walk([&](Operation *root) {
            // A queue's root: the global or the slot that is the queue, or
            // the one constructor call that builds a member or heap queue.
            const bool built = isa<cir::CallOp>(root) && root->hasAttr(kTopologyAttrName);
            if (!isa<cir::GlobalOp, cir::AllocaOp>(root) && !built) return;
            auto id = root->getAttrOfType<IntegerAttr>(kQueueIdAttrName);
            auto topo = root->getAttrOfType<TopologyAttr>(kTopologyAttrName);
            // Spsc, or spsc when the loops that start its threads each run
            // at most once: whether a pop only borrows does not depend on
            // the count, and the inline ring is chosen only at a count of one.
            if (!id || !topo || !spscWhenLoopsRunOnce(root)) return;
            const std::string label = labelOf(root);
            // Asked first: a pop of its type that the analysis could not
            // place may be one of its pops, and "nothing pops it" would be
            // wrong.
            Type queueType;
            if (auto g = dyn_cast<cir::GlobalOp>(root)) queueType = g.getSymType();
            else if (auto a = dyn_cast<cir::AllocaOp>(root)) queueType = a.getAllocaType();
            else queueType = cast<cir::PointerType>(root->getOperand(0).getType()).getPointee();
            if (anonymousPopTypes.contains(queueType)) {
                root->emitRemark() << "wtc: queue " << label
                                   << ": not borrowed: a pop of its type that the analysis could not "
                                      "place was not checked";
                return;
            }
            auto it = popsOf.find(id.getInt());
            if (it == popsOf.end() || it->second.empty()) {
                root->emitRemark() << "wtc: queue " << label << ": not borrowed: nothing pops it";
                return;
            }
            for (QueuePopOp pop : it->second) {
                if (auto r = checker.checkPop(pop, id.getInt(), queueType)) {
                    InFlightDiagnostic d = root->emitRemark()
                                           << "wtc: queue " << label << ": not borrowed: " << r->why;
                    d.attachNote(r->at->getLoc()) << "here";
                    return;
                }
            }
            root->setAttr(kBorrowedAttrName, UnitAttr::get(ctx));
            for (QueuePopOp pop : it->second) pop.setBorrowed(true);
            const bool anyTransfer = llvm::any_of(it->second, [](QueuePopOp p) { return p.getTransfer(); });
            root->emitRemark() << "wtc: queue " << label
                               << (anyTransfer ? ": every pop moves its element out or only borrows it ("
                                               : ": every pop only borrows its element (")
                               << it->second.size() << (it->second.size() == 1 ? " pop)" : " pops)");
        });
        markAllAnalysesPreserved();
    }

private:
    static std::string labelOf(Operation *root) {
        if (auto g = dyn_cast<cir::GlobalOp>(root)) return ("@" + g.getSymName()).str();
        if (auto a = dyn_cast<cir::AllocaOp>(root)) return ("%" + a.getName()).str();
        if (auto n = root->getAttrOfType<StringAttr>(kQueueNameAttrName)) return n.str();
        return "<queue>";
    }
};

} // namespace

namespace mlir::wtc {
void registerWTCBorrowAnalysisPass() { PassRegistration<WTCBorrowAnalysisPass>(); }
} // namespace mlir::wtc
