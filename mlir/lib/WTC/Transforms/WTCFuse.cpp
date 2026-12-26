// --wtc-fuse: the consumer of one queue, a std::thread, becomes a coroutine
// that the producer's thread enters after each push (docs/fuse.md,
// runtime/fuse.hpp). The queue ownership analysis has chosen the queue and
// marked the calls (fuse=, kFuseAttrName):
//
//   spawn   wtc_fuse_next() before it: the std::thread it starts is the one;
//   push    wtc_fuse_pushed(which) after it;
//   pop     wtc_fuse_point(1, queue) before it, wtc_fuse_found(1, queue, what)
//           after it;
//   look    the same with 0;
//   round   wtc_fuse_round() at the start of the loop's body, of the function,
//           or after the label.
//
// And in the whole module std::thread's start, the calls that take locks or let
// them go, and those that ask which thread they are made on go to the runtime,
// which passes on what is not the consumer's. Nothing else changes.

#include "WTC/Transforms/FusionReport.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCAttrs.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

using namespace mlir;
using namespace mlir::wtc;

namespace {

constexpr std::pair<llvm::StringLiteral, llvm::StringLiteral> kRenamed[] = {
    {"_ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE", "wtc_fuse_start_thread"},
    {"pthread_self", "wtc_fuse_pthread_self"},
    {"exit", "wtc_fuse_exit"},
    {"read", "wtc_fuse_read"},
    {"readv", "wtc_fuse_readv"},
    {"recv", "wtc_fuse_recv"},
    {"recvfrom", "wtc_fuse_recvfrom"},
    {"recvmsg", "wtc_fuse_recvmsg"},
    {"accept", "wtc_fuse_accept"},
    {"accept4", "wtc_fuse_accept4"},
    {"fgets", "wtc_fuse_fgets"},
    {"getline", "wtc_fuse_getline"},
    {"getdelim", "wtc_fuse_getdelim"},
    {"__getdelim", "wtc_fuse_getdelim"},
    {"fread", "wtc_fuse_fread"},
    {"fgetc", "wtc_fuse_fgetc"},
    {"getc", "wtc_fuse_getc"},
    {"getchar", "wtc_fuse_getchar"},
    {"quick_exit", "wtc_fuse_quick_exit"},
    {"err", "wtc_fuse_err"},
    {"errx", "wtc_fuse_errx"},
    {"pthread_sigmask", "wtc_fuse_pthread_sigmask"},
    {"sigprocmask", "wtc_fuse_sigprocmask"},
    {"__errno_location", "wtc_fuse_errno"},
    {"gettid", "wtc_fuse_gettid"},
    {"pthread_mutex_lock", "wtc_fuse_mutex_lock"},
    {"pthread_mutex_timedlock", "wtc_fuse_mutex_timedlock"},
    {"pthread_mutex_clocklock", "wtc_fuse_mutex_clocklock"},
    {"pthread_mutex_trylock", "wtc_fuse_mutex_trylock"},
    {"pthread_mutex_unlock", "wtc_fuse_mutex_unlock"},
    {"pthread_rwlock_rdlock", "wtc_fuse_rwlock_rdlock"},
    {"pthread_rwlock_tryrdlock", "wtc_fuse_rwlock_tryrdlock"},
    {"pthread_rwlock_timedrdlock", "wtc_fuse_rwlock_timedrdlock"},
    {"pthread_rwlock_clockrdlock", "wtc_fuse_rwlock_clockrdlock"},
    {"pthread_rwlock_wrlock", "wtc_fuse_rwlock_wrlock"},
    {"pthread_rwlock_trywrlock", "wtc_fuse_rwlock_trywrlock"},
    {"pthread_rwlock_timedwrlock", "wtc_fuse_rwlock_timedwrlock"},
    {"pthread_rwlock_clockwrlock", "wtc_fuse_rwlock_clockwrlock"},
    {"pthread_rwlock_unlock", "wtc_fuse_rwlock_unlock"},
    {"pthread_spin_lock", "wtc_fuse_spin_lock"},
    {"pthread_spin_trylock", "wtc_fuse_spin_trylock"},
    {"pthread_spin_unlock", "wtc_fuse_spin_unlock"},
    {"mtx_lock", "wtc_fuse_mtx_lock"},
    {"mtx_timedlock", "wtc_fuse_mtx_timedlock"},
    {"mtx_trylock", "wtc_fuse_mtx_trylock"},
    {"mtx_unlock", "wtc_fuse_mtx_unlock"},
    {"flock", "wtc_fuse_flock"},
    {"lockf", "wtc_fuse_lockf"},
    {"__cxa_guard_acquire", "wtc_fuse_static_acquire"},
    {"__cxa_guard_release", "wtc_fuse_static_release"},
    {"__cxa_guard_abort", "wtc_fuse_static_abort"},
    {"sched_setaffinity", "wtc_fuse_sched_setaffinity"},
    {"sched_getaffinity", "wtc_fuse_sched_getaffinity"},
    {"sched_yield", "wtc_fuse_sched_yield"},
    {"sleep", "wtc_fuse_sleep"},
    {"usleep", "wtc_fuse_usleep"},
    {"nanosleep", "wtc_fuse_nanosleep"},
    {"clock_nanosleep", "wtc_fuse_clock_nanosleep"},
    {"poll", "wtc_fuse_poll"},
    {"ppoll", "wtc_fuse_ppoll"},
    {"select", "wtc_fuse_select"},
    {"pselect", "wtc_fuse_pselect"},
    {"epoll_wait", "wtc_fuse_epoll_wait"},
    {"epoll_pwait", "wtc_fuse_epoll_pwait"},
    {"sched_getscheduler", "wtc_fuse_sched_getscheduler"},
    {"sched_getparam", "wtc_fuse_sched_getparam"},
};

class FusePass : public PassWrapper<FusePass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(FusePass)
    StringRef getArgument() const final { return "wtc-fuse"; }
    StringRef getDescription() const final {
        return "Run the consumer of the queue --queue-ownership-analysis=fuse= has marked on its producer's thread";
    }
    void getDependentDialects(DialectRegistry &registry) const override { registry.insert<cir::CIRDialect>(); }

    void runOnOperation() override {
        ModuleOp module = getOperation();
        MLIRContext *ctx = &getContext();
        llvm::SmallVector<Operation *> marked, numbered;
        module.walk([&](Operation *op) {
            if (op->hasAttr(kFuseAttrName)) marked.push_back(op);
            if (op->hasAttr(kFuseWhichAttrName)) numbered.push_back(op);
        });
        if (numbered.empty()) return;

        const SymbolNames names(module);
        unsigned spawns = 0;
        auto s32 = cir::IntType::get(ctx, 32, /*isSigned=*/true);
        auto nothing = cir::VoidType::get(ctx);
        auto boolean = cir::BoolType::get(ctx);
        auto declare = [&](StringRef name, cir::FuncType type) {
            auto f = module.lookupSymbol<cir::FuncOp>(name);
            if (!f) {
                OpBuilder b = OpBuilder::atBlockEnd(module.getBody());
                f = cir::FuncOp::create(b, module.getLoc(), name, type, cir::GlobalLinkageKind::ExternalLinkage);
                SymbolTable::setSymbolVisibility(f, SymbolTable::Visibility::Private);
            }
            return FlatSymbolRefAttr::get(ctx, f.getSymName());
        };
        auto ptr = cir::PointerType::get(nothing);
        // The code of WTC's own queues is the unit's, but may be in the midst
        // of something of its thread's: the consumer is not taken from there.
        auto guard = [&](Operation *op) {
            auto by = [&](OpBuilder b, int64_t n) {
                Value v = cir::ConstantOp::create(b, op->getLoc(), s32, cir::IntAttr::get(s32, n));
                cir::CallOp::create(b, op->getLoc(), declare("wtc_fuse_guard", cir::FuncType::get({s32}, nothing)), Type{}, ValueRange{v});
            };
            by(OpBuilder(op), 1);
            OpBuilder after(op);
            after.setInsertionPointAfter(op);
            by(after, -1);
        };
        auto which = [&](OpBuilder &b, Operation *op) -> Value {
            const auto n = op->getAttrOfType<IntegerAttr>(kFuseWhichAttrName).getInt();
            return cir::ConstantOp::create(b, op->getLoc(), s32, cir::IntAttr::get(s32, n));
        };
        // First the pushes: what else is put after one comes ahead of that.
        for (Operation *call : numbered) {
            auto what = call->getAttrOfType<StringAttr>(kFuseAttrName);
            if (what && what.getValue().starts_with("spawn")) continue;
            OpBuilder b(call);
            b.setInsertionPointAfter(call);
            cir::CallOp::create(b, call->getLoc(), declare("wtc_fuse_pushed", cir::FuncType::get({s32}, nothing)), Type{},
                                ValueRange{which(b, call)});
            call->removeAttr(kFuseWhichAttrName);
        }
        for (Operation *call : marked) {
            const StringRef what = call->getAttrOfType<StringAttr>(kFuseAttrName).getValue();
            call->removeAttr(kFuseAttrName);
            OpBuilder b(call);
            const Location loc = call->getLoc();
            if (what == "round") {
                if (auto f = dyn_cast<cir::FuncOp>(call)) b.setInsertionPointToStart(&f.getBody().front());
                else if (isa<cir::LabelOp>(call)) b.setInsertionPointAfter(call);
                else {
                    Region &body = isa<cir::WhileOp>(call)     ? cast<cir::WhileOp>(call).getBody()
                                   : isa<cir::DoWhileOp>(call) ? cast<cir::DoWhileOp>(call).getBody()
                                                               : cast<cir::ForOp>(call).getBody();
                    b.setInsertionPointToStart(&body.front());
                }
                cir::CallOp::create(b, loc, declare("wtc_fuse_round", cir::FuncType::get({}, nothing)), Type{}, ValueRange{});
            } else if (what == "spawn" || what == "spawn-stays") {
                ++spawns;
                if (what == "spawn-stays")
                    cir::CallOp::create(b, loc, declare("wtc_fuse_stays", cir::FuncType::get({s32}, nothing)), Type{},
                                        ValueRange{which(b, call)});
                cir::CallOp::create(b, loc, declare("wtc_fuse_next", cir::FuncType::get({s32}, nothing)), Type{},
                                    ValueRange{which(b, call)});
                call->removeAttr(kFuseWhichAttrName);
            } else if (what == "guard") {
                guard(call);
            } else {
                const Type cls = call->getAttrOfType<TypeAttr>(kFuseQueueAttrName).getValue();
                call->removeAttr(kFuseQueueAttrName);
                const bool pop = what == "pop";
                auto number = [&](OpBuilder &b, int64_t n) -> Value { return cir::ConstantOp::create(b, loc, s32, cir::IntAttr::get(s32, n)); };
                llvm::SmallVector<Value, 2> queues;
                if (Value own = ownQueue(call)) queues.push_back(cir::CastOp::create(b, loc, ptr, cir::CastKind::bitcast, own));
                else
                    for (Value q : queuesReached(call, cls))
                        queues.push_back(cir::CastOp::create(b, loc, ptr, cir::CastKind::bitcast, q));
                for (Value q : queues)
                    cir::CallOp::create(b, loc, declare("wtc_fuse_point", cir::FuncType::get({s32, ptr}, nothing)), Type{},
                                        ValueRange{number(b, pop), q});
                // What it came to: 0 nothing, 1 something, 2 it does not say,
                // 3 there is one, and it stays.
                FusionAsk ask;
                if (auto c = dyn_cast<cir::CallOp>(call)) ask = fusionAsk(c, pop);
                else if (isa<QueuePopOp>(call)) ask.kind = FusionAsk::True;
                b.setInsertionPointAfter(ask.after ? ask.after : call);
                if (isa<QueuePopOp>(call)) guard(call);
                Value truth;
                if (ask.kind == FusionAsk::True || ask.kind == FusionAsk::False || ask.kind == FusionAsk::Count) {
                    truth = call->getResult(0);
                    if (isa<cir::PointerType>(truth.getType()))
                        truth = cir::CastOp::create(b, loc, boolean, cir::CastKind::ptr_to_bool, truth);
                    else if (isa<cir::IntType>(truth.getType()))
                        truth = cir::CastOp::create(b, loc, boolean, cir::CastKind::int_to_bool, truth);
                } else if (ask.kind == FusionAsk::Optional) {
                    auto bytes = cir::PointerType::get(cir::IntType::get(ctx, 8, /*isSigned=*/false));
                    auto s64 = cir::IntType::get(ctx, 64, /*isSigned=*/true);
                    Value at = cir::CastOp::create(b, loc, bytes, cir::CastKind::bitcast, ask.optional);
                    Value far = cir::ConstantOp::create(b, loc, s64, cir::IntAttr::get(s64, ask.engaged));
                    at = cir::PtrStrideOp::create(b, loc, bytes, at, far);
                    at = cir::CastOp::create(b, loc, cir::PointerType::get(boolean), cir::CastKind::bitcast, at);
                    truth = cir::LoadOp::create(b, loc, at);
                }
                Value found = truth ? Value(cir::CastOp::create(b, loc, s32, cir::CastKind::bool_to_int, truth)) : number(b, ask.takes ? 1 : 2);
                if (ask.kind == FusionAsk::False)
                    found = cir::SubOp::create(b, loc, number(b, 1), found);
                // How many: more than none may still be too few.
                if (ask.kind == FusionAsk::Count)
                    found = cir::AddOp::create(b, loc, found, found);
                if (truth && ask.stays && ask.kind != FusionAsk::Count)
                    found = cir::MulOp::create(b, loc, found, number(b, 3));
                for (Value q : queues)
                    cir::CallOp::create(b, loc, declare("wtc_fuse_found", cir::FuncType::get({s32, ptr, s32}, nothing)), Type{},
                                        ValueRange{number(b, pop), q, found});
            }
        }
        // errno is read and written by a call each: the consumer may be taken
        // to its own thread between its address and its use.
        if (auto f = module.lookupSymbol<cir::FuncOp>("__errno_location"); f && f.getBody().empty()) {
            llvm::SmallVector<cir::CallOp> asks;
            module.walk([&](cir::CallOp c) {
                if (c.getCallee() && *c.getCallee() == "__errno_location") asks.push_back(c);
            });
            for (cir::CallOp c : asks)
                for (Operation *u : llvm::make_early_inc_range(c->getResult(0).getUsers())) {
                    OpBuilder b(u);
                    if (auto ld = dyn_cast<cir::LoadOp>(u)) {
                        auto now = cir::CallOp::create(b, ld.getLoc(), declare("wtc_fuse_errno_now", cir::FuncType::get({}, s32)), s32, ValueRange{});
                        ld.replaceAllUsesWith(now->getResult(0));
                        ld.erase();
                    } else if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getValue() != c->getResult(0)) {
                        cir::CallOp::create(b, st.getLoc(), declare("wtc_fuse_errno_set", cir::FuncType::get({s32}, nothing)), Type{},
                                            ValueRange{st.getValue()});
                        st.erase();
                    }
                }
        }
        for (auto [from, to] : kRenamed) {
            auto f = module.lookupSymbol<cir::FuncOp>(from);
            if (!f || !f.getBody().empty()) continue;
            auto callee = declare(to, f.getFunctionType());
            module.walk([&, from = from](cir::CallOp call) {
                if (!call.getCallee() || *call.getCallee() != from) return;
                call.setCalleeAttr(callee);
                // No constant to the compiler: a switch changes the answer.
                if (call->hasAttr("side_effect")) call->setAttr("side_effect", cir::SideEffectAttr::get(ctx, cir::SideEffect::All));
            });
            // Its address, in the code or in a table.
            if (failed(SymbolTable::replaceAllSymbolUses(f, StringAttr::get(ctx, to), module)))
                return module.emitError() << "wtc: fuse: a use of " << from << " cannot be told", signalPassFailure();
        }
        module.emitRemark() << "wtc: fuse: " << (spawns == 1 ? "the consumer runs on its producer's thread" : "the consumers run on their producers' threads")
                            << ", entered after each push";
    }
};

}  // namespace

namespace mlir::wtc {
void registerWTCFusePass() { PassRegistration<FusePass>(); }
}  // namespace mlir::wtc
