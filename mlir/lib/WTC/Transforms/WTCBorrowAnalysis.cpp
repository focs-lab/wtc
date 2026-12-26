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
#include "llvm/Demangle/Demangle.h"

#include <cstdlib>
#include <optional>
#include <string>

using namespace mlir;
using namespace mlir::wtc;

// Does the consumer of a queue only borrow what it pops?
//
// The shim's try_pop returns a shared_ptr to an element it allocates. Where
// the program never copies that shared_ptr or gives it away, the element
// ends with the local variable that holds it, and may as well live beside
// it: the pop moves the element out of the ring into the consumer's own
// frame, and the shared_ptr points there and owns nothing
// (topology::spsc_inline; the lowering makes the room, LowerWTCToCIR.cpp).
// This pass proves that for every pop of a queue already proved spsc, or
// proved spsc when the loops that start its threads run at most once
// (Utils.h, spscWhenLoopsRunOnce). For each pop, whose shared_ptr the
// compiler builds in a stack slot (the hidden return slot of try_pop):
//
//   (a) the slot is used only by this pop, its lifetime markers, and members
//       of shared_ptr that neither copy nor share it: operator bool, get,
//       operator*, operator->, comparison with nullptr, the destructor.
//       Anything else -- a copy, a move, a swap, reset, an assignment,
//       use_count, owner_before, a weak_ptr or an aliasing shared_ptr made
//       of it, a second pop into it, passing it on -- could keep the element
//       alive or observe that nothing owns it.
//   (b) a pointer into the element, from get, * or ->, is only read
//       through, written through, stepped into a member or element,
//       compared, kept in a local slot whose address goes nowhere, pushed
//       on to a queue (which copies it), or passed to a function with a body
//       that treats its parameter the same way.
//       It is never stored anywhere else, returned, or turned into an
//       integer, so nothing can reach the element after the slot is gone.
//   (c) the function calls no setjmp. An element on the heap keeps what was
//       written to it before a longjmp; a local variable need not.
//
// Why that is enough. By (a) the variable is the element's only owner, so
// in the program as written the element is destroyed exactly where the
// variable is, and any use of it later is an error of the program's. The
// room is allocated beside the variable, by the same function call, and
// lives at least as long. Nothing of the queue's is kept once the pop has
// returned, so what becomes of the queue then does not matter: another pop,
// its destruction, by whichever thread, a call nobody can see into. Nor
// does how control reaches the pop again, by a loop, a goto or a handler:
// the variable was destroyed on the way, and the room holds nothing the
// program may still read. A pointer kept in a local variable over that
// point is as dangling as it was. A recursive call has a frame, and room,
// of its own. A pop that is not reached, or finds the queue empty, leaves
// the room as it was, and the pointer null. The element's move runs once,
// inside the pop, and may not throw there, exactly as when the pop
// allocates; the address it is moved to is as aligned as its type asks.
//
// What the room does not do is run the element's destructor when the
// variable goes, so the type has to have a trivial one; that, and a bound on
// its size, the shim checks (kInlineOk in shim/queue.hpp). The rooms of one
// function are apart even where no two elements live at once, so their sum has
// the same bound: a pop past it allocates (boundFrames). It is counted before
// anything is inlined. LLVM lets the rooms of inlined calls share the frame,
// but not at -O0, where always_inline functions called one after another add up.
//
// A queue is borrowed only if every one of its pops passes; the root then
// gets wtc.borrowed and each pop `borrowed`. A remark names the first use
// that stands in the way otherwise. What a pop does with its element does
// not depend on which queue it came from, so one that may act on several (a
// helper every stage calls with its own) is each one's pop.

namespace {

enum class SharedPtrMember { None, Bool, Get, Deref, Arrow, Dtor, CompareNull };

// What a call into the standard library's shared_ptr is, by its demangled
// name rather than its mangling, which differs between libstdc++ and libc++
// and between versions of each (inline namespaces, ABI tags).
SharedPtrMember classifySharedPtrCall(cir::FuncOp f) {
    if (!f) return SharedPtrMember::None;
    const std::string mangled = mangledName(f.getSymName());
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
    std::optional<Refusal> checkPop(QueuePopOp pop);

private:
    // (function, parameter) -> does that function only borrow through it?
    // Seeded optimistically on entry, so recursion through the same
    // parameter adds nothing; every other use is still checked.
    llvm::DenseMap<std::pair<Operation *, unsigned>, bool> paramMemo;
    // The local slots whose loads this pop's walk has followed: a pointer
    // that steps through the element, a range-for's, is stored where it was
    // loaded from.
    llvm::DenseSet<Operation *> followed;

    std::optional<Refusal> checkSlotUses(Value v, QueuePopOp pop);
    std::optional<Refusal> checkPointer(Value p, unsigned depth);
    bool paramOnlyBorrows(cir::FuncOp f, unsigned idx, unsigned depth);
};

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
            if (!followed.insert(slot).second) continue;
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

std::optional<Refusal> BorrowChecker::checkPop(QueuePopOp pop) {
    // A transfer moves the element into the program's own object and keeps
    // nothing of the queue's: it borrows nothing, so it stands in the way
    // of nothing.
    if (pop.getTransfer()) return std::nullopt;
    Value out = pop.getOut();
    if (!out) return Refusal{pop, "the popped value is not returned through a slot"};
    auto slot = out.getDefiningOp<cir::AllocaOp>();
    if (!slot) return Refusal{pop, "the popped value is written somewhere other than a local slot"};
    Operation *twice = nullptr;
    pop->getParentOfType<cir::FuncOp>().walk([&](Operation *op) {
        if (returnsTwice(op)) twice = op;
    });
    if (twice) return Refusal{twice, "a longjmp may come back to the function that holds the element"};
    followed.clear();
    return checkSlotUses(slot.getResult(), pop);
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
        module.walk([&](QueuePopOp pop) {
            if (auto id = pop.getQueueIdAttr()) popsOf[id.getInt()].push_back(pop);
            else if (auto ids = pop->getAttrOfType<DenseI64ArrayAttr>(kQueueIdsAttrName))
                for (int64_t i : ids.asArrayRef()) popsOf[i].push_back(pop);
        });

        BorrowChecker checker;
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
            auto it = popsOf.find(id.getInt());
            if (it == popsOf.end() || it->second.empty()) {
                root->emitRemark() << "wtc: queue " << label << ": not borrowed: nothing pops it";
                return;
            }
            for (QueuePopOp pop : it->second) {
                if (auto r = checker.checkPop(pop)) {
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
        boundFrames(module);
        markAllAnalysesPreserved();
    }

private:
    // As much of a function's frame as its popped elements may take: what the
    // shim allows for one (kInlineOk). A thread's stack may be 16 KiB.
    static constexpr uint64_t kMostOfAFrame = 1024;

    static void boundFrames(ModuleOp module) {
        const DataLayout dl(module);
        // The room each type of pop asks for, by what the shim's function for
        // it takes after the call's own arguments (LowerWTCToCIR.cpp).
        llvm::DenseMap<Type, uint64_t> room;
        module.walk([&](cir::FuncOp f) {
            if (hasAnnotation(f, "wtc_impl_spsc_inline_try_pop") && f.getNumArguments() == 3)
                if (auto p = dyn_cast<cir::PointerType>(f.getArgumentTypes()[2]))
                    // Incomplete where the element is of a type that never
                    // goes there: nothing looks into it.
                    if (auto r = dyn_cast<cir::RecordType>(p.getPointee()); r && !r.isIncomplete())
                        room[f.getArgumentTypes()[0]] = dl.getTypeSize(r).getFixedValue();
        });
        module.walk([&](cir::FuncOp f) {
            uint64_t taken = 0;
            f.walk([&](QueuePopOp pop) {
                if (!pop.getBorrowed() || pop.getTransfer()) return;
                const uint64_t bytes = room.lookup(pop.getOut().getType());
                if (taken + bytes <= kMostOfAFrame) {
                    taken += bytes;
                    return;
                }
                pop.setBorrowed(false);
                pop.emitRemark() << "wtc: this pop allocates its element: the function's other pops leave "
                                 << kMostOfAFrame - taken << " bytes of its frame, and it needs " << bytes;
            });
        });
    }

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
