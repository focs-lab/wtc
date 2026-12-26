#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCOps.h"

using namespace mlir;
using namespace mlir::wtc;

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Transforms/DialectConversion.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringMap.h"

#include <type_traits>

// Lowers wtc operations back to the CIR calls they were lifted from. The
// call is rebuilt from what lifting recorded: the callee, the handle's CIR
// type, and the original argument attributes, which restore the hidden
// return-slot marker where there was one. An operation that carries none of
// that cannot be lowered and says so; it used to segfault.
//
// A push or a try_pop whose `impl` names one implementation, and not the
// general-purpose one, calls that implementation's own entry point instead,
// where the shim has one for the queue's type (EntryPoints below). The
// shim's push and try_pop are a switch over every implementation, too big
// to inline, so even a queue proved spsc paid a call for an operation of a
// few instructions. The entry point of a try_pop that only borrows takes, after
// the call's own arguments, memory to move the element into: an alloca made
// here, beside the one that holds the shared_ptr.
//
// The casts this leaves behind are reconciled by --reconcile-unrealized-casts,
// which must follow this pass before cir-translate sees the module.

namespace {

struct WTCToCirConversionTarget : public ConversionTarget {
    WTCToCirConversionTarget(MLIRContext &ctx) : ConversionTarget(ctx) {
        addLegalDialect<cir::CIRDialect>();
        addLegalOp<mlir::UnrealizedConversionCastOp>();
        addIllegalDialect<WTCDialect>();
    }
};

// The shim's entry points for one implementation: functions annotated
// wtc_impl_<implementation>_<operation> (shim/queue.hpp), each what the
// function the operation was lifted from does, on every queue, with that
// implementation's code first. Which one to call is therefore a guess that
// costs time when it is wrong and nothing else. It has to be: the call may
// be in an inline function or a template instance, of which the linker may
// give this file's copy to another file, whose queues are its own.
//
// `impl` is the guess. An operation that may act on several queues, or on
// one built with a tag chosen at run time, carries the general-purpose
// implementation (WTCSpecialize.cpp, recordImplementations) and keeps its
// call.
class EntryPoints {
public:
    explicit EntryPoints(ModuleOp module) {
        // Collected before the conversion runs, which rewrites the module.
        module.walk([&](cir::FuncOp f) {
            functions.try_emplace(f.getSymName(), f);
            auto annotations = f.getAnnotationsAttr();
            if (!annotations || f.getNumArguments() == 0) return;
            for (Attribute a : annotations)
                if (auto ann = dyn_cast<cir::AnnotationAttr>(a);
                    ann && ann.getName().getValue().starts_with("wtc_impl_"))
                    entries[ann.getName().getValue()].push_back(f);
        });
    }

    // What to call for a try_pop that only borrows, and the type and the
    // alignment of the memory it moves the element into. Whatever queue it
    // meets, for what was proved is about the pop: one that serves several has
    // no single implementation. None where the element's type never goes there,
    // whose room is of an incomplete type, nor where the shared_ptr's slot is
    // not in sight: the memory has to be of the same function and to live as
    // long.
    struct FramePop {
        cir::FuncOp entry;
        cir::AllocaOp slot;
        IntegerAttr align;
    };
    std::optional<FramePop> framePop(QueuePopOp op) const {
        if (!op.getBorrowed() || op.getTransfer() || !op.getOut()) return std::nullopt;
        auto slot = op.getOut().getDefiningOp<cir::AllocaOp>();
        cir::FuncOp original = functions.lookup(op.getFallbackImplAttr().getValue());
        auto it = entries.find("wtc_impl_spsc_inline_try_pop");
        if (!slot || !original || it == entries.end()) return std::nullopt;
        for (cir::FuncOp f : it->second)
            if (auto align = f.getNumArguments() == 3 ? f.getArgAttrOfType<IntegerAttr>(2, "llvm.align") : IntegerAttr();
                align && f.getArgumentTypes().drop_back() == original.getArgumentTypes()) {
                auto room = dyn_cast<cir::PointerType>(f.getArgumentTypes()[2]);
                auto record = room ? dyn_cast<cir::RecordType>(room.getPointee()) : cir::RecordType();
                if (!record || record.isIncomplete()) return std::nullopt;
                return FramePop{f, slot, align};
            }
        return std::nullopt;
    }

    // What to call for any other `op`: the entry point of its implementation,
    // or the function it was lifted from.
    template <class Op>
    FlatSymbolRefAttr calleeFor(Op op) const {
        FlatSymbolRefAttr fallback = op.getFallbackImplAttr();
        const std::optional<Impl> impl = op.getImpl();
        if (!impl || *impl == Impl::generic || op.getBounded() || op.getWait() || op.getBatch()) return fallback;
        StringRef operation;
        if constexpr (std::is_same_v<Op, QueuePushOp>) {
            if (op.getOverrun() || op.getPushed()) return fallback;
            operation = "push";
        } else {
            operation = op.getTransfer() ? "try_pop_into" : "try_pop";
        }
        auto it = entries.find(("wtc_impl_" + stringifyImpl(*impl) + "_" + operation).str());
        cir::FuncOp original = functions.lookup(fallback.getValue());
        if (it == entries.end() || !original) return fallback;
        // The same function type is the same queue type, the same element
        // and the same calling convention, so the operands and the argument
        // attributes recorded for the original fit. It does not tell the
        // copying push from the moving one.
        for (cir::FuncOp f : it->second)
            if (f.getFunctionType() == original.getFunctionType() &&
                (operation != "push" || takesRvalue(f) == takesRvalue(original)))
                return FlatSymbolRefAttr::get(f.getSymNameAttr());
        return fallback;
    }

private:
    llvm::StringMap<llvm::SmallVector<cir::FuncOp, 2>> entries;
    llvm::DenseMap<StringRef, cir::FuncOp> functions;
};

template <class Op>
LogicalResult requireFallback(Op op, FlatSymbolRefAttr callee, TypeAttr sourceType) {
    if (!callee || !sourceType)
        return op.emitError("wtc: cannot lower an operation that carries no fallback implementation; "
                            "it was not produced by lifting");
    return success();
}

cir::CallOp rebuildCall(ConversionPatternRewriter &rewriter, Location loc,
                        FlatSymbolRefAttr callee, Type resultType, ValueRange operands,
                        ArrayAttr argAttrs) {
    auto call = cir::CallOp::create(rewriter, loc, callee, resultType, operands);
    if (argAttrs)
        call.setArgAttrsAttr(argAttrs);
    return call;
}

struct LowerMutexLockPattern : public OpConversionPattern<LockOp> {
    using OpConversionPattern::OpConversionPattern;
    LogicalResult matchAndRewrite(LockOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        if (failed(requireFallback(op, op.getFallbackImplAttr(), op.getSourceMutexTypeAttr())))
            return failure();
        Value mutex = mlir::UnrealizedConversionCastOp::create(
            rewriter, op.getLoc(), op.getSourceMutexTypeAttr().getValue(), adaptor.getMutex()).getResult(0);
        rebuildCall(rewriter, op.getLoc(), op.getFallbackImplAttr(), Type{}, ValueRange{mutex},
                    op.getSourceArgAttrsAttr());
        rewriter.eraseOp(op);
        return success();
    }
};

struct LowerMutexUnlockPattern : public OpConversionPattern<UnlockOp> {
    using OpConversionPattern::OpConversionPattern;
    LogicalResult matchAndRewrite(UnlockOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        if (failed(requireFallback(op, op.getFallbackImplAttr(), op.getSourceMutexTypeAttr())))
            return failure();
        Value mutex = mlir::UnrealizedConversionCastOp::create(
            rewriter, op.getLoc(), op.getSourceMutexTypeAttr().getValue(), adaptor.getMutex()).getResult(0);
        rebuildCall(rewriter, op.getLoc(), op.getFallbackImplAttr(), Type{}, ValueRange{mutex},
                    op.getSourceArgAttrsAttr());
        rewriter.eraseOp(op);
        return success();
    }
};

struct LowerQueuePushPattern : public OpConversionPattern<QueuePushOp> {
    const EntryPoints &entryPoints;
    LowerQueuePushPattern(MLIRContext *ctx, const EntryPoints &entryPoints)
        : OpConversionPattern(ctx), entryPoints(entryPoints) {}
    LogicalResult matchAndRewrite(QueuePushOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        if (failed(requireFallback(op, op.getFallbackImplAttr(), op.getSourceQueueTypeAttr())))
            return failure();
        const FlatSymbolRefAttr callee = entryPoints.calleeFor(op);
        Value queue = mlir::UnrealizedConversionCastOp::create(
            rewriter, op.getLoc(), op.getSourceQueueTypeAttr().getValue(), adaptor.getQueue()).getResult(0);
        // A try_push and a batch answer; the other pushes return nothing.
        llvm::SmallVector<Value, 6> operands{queue, adaptor.getValue()};
        operands.append(adaptor.getMore().begin(), adaptor.getMore().end());
        auto call = rebuildCall(rewriter, op.getLoc(), callee,
                                op.getPushed() ? op.getPushed().getType() : Type{}, operands,
                                op.getSourceArgAttrsAttr());
        if (op.getPushed()) rewriter.replaceOp(op, call->getResults());
        else rewriter.eraseOp(op);
        return success();
    }
};

struct LowerQueuePopPattern : public OpConversionPattern<QueuePopOp> {
    const EntryPoints &entryPoints;
    LowerQueuePopPattern(MLIRContext *ctx, const EntryPoints &entryPoints)
        : OpConversionPattern(ctx), entryPoints(entryPoints) {}
    LogicalResult matchAndRewrite(QueuePopOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        if (failed(requireFallback(op, op.getFallbackImplAttr(), op.getSourceQueueTypeAttr())))
            return failure();
        const FlatSymbolRefAttr callee = entryPoints.calleeFor(op);
        Value queue = mlir::UnrealizedConversionCastOp::create(
            rewriter, op.getLoc(), op.getSourceQueueTypeAttr().getValue(), adaptor.getQueue()).getResult(0);
        ValueRange args = adaptor.getArgs();
        if (!args.empty()) {
            // Return-slot form: the slot comes first, as in the original
            // call; a transfer's object comes after the queue, as try_pop(T&)
            // takes it, and a waiting pop's limit after the object.
            if (op.getTransfer()) {
                SmallVector<Value, 3> operands{queue};
                operands.append(args.begin(), args.end());
                auto call = rebuildCall(rewriter, op.getLoc(), callee,
                                        op.getNumResults() ? op.getResult(0).getType() : Type{},
                                        operands, op.getSourceArgAttrsAttr());
                if (op.getNumResults()) rewriter.replaceOp(op, call->getResults());
                else rewriter.eraseOp(op);
                return success();
            }
            if (auto pop = entryPoints.framePop(op)) {
                OpBuilder::InsertionGuard here(rewriter);
                rewriter.setInsertionPoint(pop->slot);
                Value room = cir::AllocaOp::create(rewriter, op.getLoc(),
                                                   cast<cir::PointerType>(pop->entry.getArgumentTypes()[2]),
                                                   "wtc.element", pop->align);
                rewriter.setInsertionPoint(op);
                rebuildCall(rewriter, op.getLoc(), FlatSymbolRefAttr::get(pop->entry.getSymNameAttr()), Type{},
                            ValueRange{args.front(), queue, room}, pop->entry.getArgAttrsAttr());
                rewriter.eraseOp(op);
                return success();
            }
            rebuildCall(rewriter, op.getLoc(), callee, Type{},
                        ValueRange{args.front(), queue}, op.getSourceArgAttrsAttr());
            rewriter.eraseOp(op);
            return success();
        }
        auto call = rebuildCall(rewriter, op.getLoc(), callee,
                                op.getValue().getType(), ValueRange{queue}, op.getSourceArgAttrsAttr());
        rewriter.replaceOp(op, call->getResults());
        return success();
    }
};

// The three batch operations lower alike: the queue cast back to its source
// type, then the batch and, for push_deferred, the value.
template <class Op>
struct LowerQueueBatchPattern : public OpConversionPattern<Op> {
    using OpConversionPattern<Op>::OpConversionPattern;
    LogicalResult matchAndRewrite(Op op, typename Op::Adaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        if (failed(requireFallback(op, op.getFallbackImplAttr(), op.getSourceQueueTypeAttr())))
            return failure();
        Value queue = mlir::UnrealizedConversionCastOp::create(
            rewriter, op.getLoc(), op.getSourceQueueTypeAttr().getValue(), adaptor.getQueue()).getResult(0);
        llvm::SmallVector<Value, 3> operands{queue, adaptor.getBatch()};
        if constexpr (std::is_same_v<Op, QueuePushDeferredOp>) operands.push_back(adaptor.getValue());
        rebuildCall(rewriter, op.getLoc(), op.getFallbackImplAttr(), Type{}, operands,
                    op.getSourceArgAttrsAttr());
        rewriter.eraseOp(op);
        return success();
    }
};

// The three lock-batch operations lower alike: the mutex cast back to its
// source type, then the batch.
template <class Op>
struct LowerLockBatchPattern : public OpConversionPattern<Op> {
    using OpConversionPattern<Op>::OpConversionPattern;
    LogicalResult matchAndRewrite(Op op, typename Op::Adaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        if (failed(requireFallback(op, op.getFallbackImplAttr(), op.getSourceMutexTypeAttr())))
            return failure();
        Value mutex = mlir::UnrealizedConversionCastOp::create(
            rewriter, op.getLoc(), op.getSourceMutexTypeAttr().getValue(), adaptor.getMutex()).getResult(0);
        rebuildCall(rewriter, op.getLoc(), op.getFallbackImplAttr(), Type{},
                    ValueRange{mutex, adaptor.getBatch()}, op.getSourceArgAttrsAttr());
        rewriter.eraseOp(op);
        return success();
    }
};

// A delegated section (wtc.delegate) becomes the runtime's call:
// wtc_delegate_run(mutex, section, env), the mutex's address and the
// section's made void * and a pointer to the function, which the pass
// declares before the conversion runs (runtime/delegate.hpp).
constexpr llvm::StringLiteral kDelegateRun = "wtc_delegate_run";

struct LowerDelegatePattern : public OpConversionPattern<DelegateOp> {
    using OpConversionPattern::OpConversionPattern;
    LogicalResult matchAndRewrite(DelegateOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        auto module = op->getParentOfType<ModuleOp>();
        auto section = module.lookupSymbol<cir::FuncOp>(op.getSectionAttr());
        auto run = module.lookupSymbol<cir::FuncOp>(kDelegateRun);
        if (!section || !run) return op.emitError("wtc: cannot lower a delegated section without its function");
        Location loc = op.getLoc();
        auto voidPtr = cir::PointerType::get(cir::VoidType::get(op.getContext()));
        Value key = cir::CastOp::create(rewriter, loc, voidPtr, cir::CastKind::bitcast, adaptor.getMutex());
        Value fn = cir::GetGlobalOp::create(rewriter, loc, cir::PointerType::get(section.getFunctionType()),
                                            section.getSymName());
        auto call = cir::CallOp::create(rewriter, loc, FlatSymbolRefAttr::get(run.getSymNameAttr()),
                                        op.getExit().getType(), ValueRange{key, fn, adaptor.getEnv()});
        rewriter.replaceOp(op, call->getResults());
        return success();
    }
};

// The shim's operations are annotated so that the passes find them, and some
// are gnu::used, called or not, so that a pass may call them. LLVM keeps
// what either names. Once the operations are lowered both have served, and
// what nothing calls would stay in the program for every element type:
// every implementation of push, say, for a queue that is always a ring. A
// function every file that calls it has its own copy of (inline, a template
// instance) may go when nothing here calls it.
void releaseShim(ModuleOp module) {
    // Not the marks a program puts on functions of its own (wtc_batch,
    // wtc_progress_*), which it may keep for reasons of its own.
    auto shims = [](StringRef name) {
        return name.starts_with("wtc_queue_") || name.starts_with("wtc_mutex_") || name.starts_with("wtc_impl_");
    };
    llvm::DenseSet<StringRef> released;
    module.walk([&](cir::FuncOp f) {
        auto annotations = f.getAnnotationsAttr();
        if (!annotations || !cir::isDiscardableIfUnused(f.getLinkage())) return;
        SmallVector<Attribute, 2> kept;
        for (Attribute a : annotations)
            if (auto ann = dyn_cast<cir::AnnotationAttr>(a); !ann || !shims(ann.getName().getValue())) kept.push_back(a);
        if (kept.size() == annotations.size()) return;
        released.insert(f.getSymName());
        if (kept.empty()) f.removeAnnotationsAttr();
        else f.setAnnotationsAttr(ArrayAttr::get(f.getContext(), kept));
    });
    auto used = module.lookupSymbol<cir::GlobalOp>("llvm.compiler.used");
    auto list = used && used.getInitialValue() ? dyn_cast<cir::ConstArrayAttr>(*used.getInitialValue())
                                               : cir::ConstArrayAttr();
    auto elements = list ? dyn_cast<ArrayAttr>(list.getElts()) : ArrayAttr();
    if (!elements || released.empty()) return;
    SmallVector<Attribute, 8> kept;
    for (Attribute e : elements)
        if (auto view = dyn_cast<cir::GlobalViewAttr>(e); !view || !released.contains(view.getSymbol().getValue()))
            kept.push_back(e);
    if (kept.empty()) {
        used.erase();
        return;
    }
    auto type = cir::ArrayType::get(cast<cir::ArrayType>(list.getType()).getElementType(), kept.size());
    used.setSymType(type);
    used.setInitialValueAttr(cir::ConstArrayAttr::get(type, ArrayAttr::get(module.getContext(), kept)));
}

struct LowerWTCToCIRPass : public PassWrapper<LowerWTCToCIRPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(LowerWTCToCIRPass)

    StringRef getArgument() const final { return "lower-wtc-to-cir"; }
    StringRef getDescription() const final {
        return "Lower wtc dialect operations back down to CIR calls "
               "(follow with --reconcile-unrealized-casts)";
    }

    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<mlir::wtc::WTCDialect>();
        registry.insert<cir::CIRDialect>();
    }

    void runOnOperation() override {
        MLIRContext *context = &getContext();
        // The runtime's entry point for delegated sections, declared once
        // for every wtc.delegate: int wtc_delegate_run(void *, int (*)(void *), void *).
        ModuleOp module = getOperation();
        DelegateOp anyDelegate;
        module.walk([&](DelegateOp op) {
            anyDelegate = op;
            return WalkResult::interrupt();
        });
        if (anyDelegate && !module.lookupSymbol<cir::FuncOp>(kDelegateRun)) {
            auto voidPtr = cir::PointerType::get(cir::VoidType::get(context));
            Type exit = anyDelegate.getExit().getType();
            auto sectionType = cir::FuncType::get({voidPtr}, exit);
            OpBuilder b = OpBuilder::atBlockEnd(module.getBody());
            auto run = cir::FuncOp::create(b, module.getLoc(), kDelegateRun,
                                           cir::FuncType::get({voidPtr, cir::PointerType::get(sectionType), voidPtr}, exit));
            SymbolTable::setSymbolVisibility(run, SymbolTable::Visibility::Private);
        }
        WTCToCirConversionTarget target(*context);
        RewritePatternSet patterns(context);
        const EntryPoints entryPoints(module);
        patterns.add<LowerQueuePushPattern, LowerQueuePopPattern>(context, entryPoints);
        patterns.add<LowerMutexLockPattern, LowerMutexUnlockPattern,
                     LowerQueueBatchPattern<QueueBatchBeginOp>,
                     LowerQueueBatchPattern<QueuePushDeferredOp>,
                     LowerQueueBatchPattern<QueueBatchEndOp>,
                     LowerLockBatchPattern<LockBatchBeginOp>,
                     LowerLockBatchPattern<LockBatchStepOp>,
                     LowerLockBatchPattern<LockBatchEndOp>,
                     LowerDelegatePattern>(context);
        if (failed(applyPartialConversion(getOperation(), target, std::move(patterns))))
            return signalPassFailure();

        // A module is not pure CIR while it still carries attributes of our
        // dialect. The verdict is left on globals and allocas for the
        // specialisation pass and for tests to read; by the time we are here
        // it has been consumed, and anything downstream that does not know
        // the dialect refuses the module. cir-translate does exactly that:
        // "attribute created with unregistered dialect", after a successful
        // compile, with the pipeline's last step the one that fails.
        StringRef ourPrefix = WTCDialect::getDialectNamespace();
        getOperation()->walk([&](Operation *op) {
            SmallVector<StringAttr, 4> drop;
            for (NamedAttribute attr : op->getDiscardableAttrs()) {
                StringRef name = attr.getName().getValue();
                if (name.starts_with(ourPrefix) &&
                    name.drop_front(ourPrefix.size()).starts_with("."))
                    drop.push_back(attr.getName());
            }
            for (StringAttr name : drop)
                op->removeDiscardableAttr(name);
        });
        releaseShim(module);
    }
};

} // namespace

namespace mlir::wtc {
    void registerLowerWTCToCIRPass() {
        PassRegistration<LowerWTCToCIRPass>();
    }
}
