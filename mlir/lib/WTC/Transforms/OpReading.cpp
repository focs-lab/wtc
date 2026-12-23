#include "WTC/Transforms/OpReading.h"
#include "WTC/Transforms/Blocking.h"
#include "WTC/Transforms/Passes.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <vector>

using namespace mlir;
using namespace mlir::wtc;

namespace {

struct Row {
    OpReading reading;
    const char *names;  // separated by spaces, without the dialect's prefix
    const char *why = "";
};

constexpr Row kRows[] = {
    // Values: integers, bits, pointers, records, vectors.
    {OpReading::Value, "const cast select cmp cmp3way add sub mul div rem inc dec minus not and or xor shift rotate "
                       "max min abs add.overflow sub.overflow mul.overflow clz ctz clrsb ffs popcount parity "
                       "bitreverse byte_swap builtin_int_cast is_constant expect assume freeze launder objsize "
                       "block_address token.none is_fp_class signbit copysign fneg fabs"},
    {OpReading::Value, "complex.create complex.real complex.imag complex.real_ptr complex.imag_ptr complex.conj "
                       "extract_member insert_member vec.create vec.extract vec.insert vec.shuffle "
                       "vec.shuffle.dynamic vec.splat vec.ternary vec.cmp"},
    // Addresses.
    {OpReading::Value, "get_global get_member get_element get_runtime_member ptr_stride ptr_diff "
                       "base_class_addr derived_class_addr base_data_member derived_data_member base_method "
                       "derived_method get_method vtable.address_point vtable.get_type_info "
                       "vtable.get_virtual_fn_addr vtable.get_vptr vtt.address_point"},
    // Memory, by plain accesses; load and store may be atomic (below).
    {OpReading::Plain, "alloca stacksave stackrestore copy get_bitfield set_bitfield clear_padding libc.memchr "
                       "libc.memcpy libc.memmove libc.memset std.find std.strlen vec.masked_load prefetch clear_cache lifetime.start "
                       "lifetime.end va_start va_arg va_copy va_end"},
    {OpReading::Atomic, "load store atomic.cmpxchg atomic.fetch atomic.xchg atomic.test_and_set atomic.clear "
                        "atomic.fence"},
    // Control, and the shape of a module.
    {OpReading::Plain, "func global scope if ternary switch switch.flat case for while do condition yield break "
                       "continue return br brcond goto label indirect_goto indirect_br trap unreachable try "
                       "cleanup.scope array.ctor array.dtor"},
    // Exceptions: catching one, and going on unwinding. Throwing is read by
    // its contents.
    {OpReading::Plain, "begin_catch end_catch catch_param init_catch_param begin_cleanup end_cleanup resume "
                       "resume.flat eh.dispatch eh.inflight_exception eh.initiate eh.terminate eh.typeid "
                       "eh.unexpected"},
    {OpReading::Contents, "call try_call asm call_llvm_intrinsic throw try_throw alloc.exception"},
    // Floating point.
    {OpReading::Float, "fadd fsub fmul fdiv frem fma fmuladd fmod sqrt sin cos tan asin acos atan atan2 sinh cosh "
                       "tanh exp exp2 exp10 log log2 log10 pow ceil floor trunc round roundeven rint nearbyint "
                       "lrint llrint lround llround fmaxnum fminnum fmaximum fminimum modf frexp complex.add "
                       "complex.sub complex.mul complex.div"},
    // What depends on the thread and waits for nothing.
    {OpReading::Thread, "frame_address address_of_return_address", "it reads the address of a stack frame"},
    {OpReading::Thread, "return_address", "it reads the address its function returns to"},
    {OpReading::Thread, "cpuid", "it reads which CPU it runs on (cpuid)"},
    // Known, and not read.
    {OpReading::NotRead, "await co_return coro.body coro.intrinsic.alloc coro.intrinsic.begin "
                         "coro.intrinsic.destroy coro.intrinsic.done coro.intrinsic.end coro.intrinsic.free "
                         "coro.intrinsic.id coro.intrinsic.promise coro.intrinsic.resume coro.intrinsic.size",
     "a coroutine's: the code it goes on with is not known here"},
    {OpReading::NotRead, "eh.setjmp eh.longjmp", "a jump out of its function, or a second return into it"},
    {OpReading::NotRead, "local_init", "the initialisation of a static or thread-local variable, behind a guard"},
    {OpReading::NotRead, "delete_array", "a run of destructors, and the deallocation, which it does not show"},
    {OpReading::NotRead, "dyn_cast", "a call into the C++ runtime, which for a reference may throw"},
    {OpReading::NotRead, "construct_catch_param", "a copy constructor it does not show"},
};

const llvm::StringMap<OpFacts> &table() {
    static const llvm::StringMap<OpFacts> t = [] {
        llvm::StringMap<OpFacts> m;
        for (const Row &r : kRows) {
            llvm::SmallVector<StringRef, 64> names;
            StringRef(r.names).split(names, ' ', -1, /*KeepEmpty=*/false);
            for (StringRef n : names) m[("cir." + n).str()] = OpFacts{r.reading, r.why};
        }
        return m;
    }();
    return t;
}

// The intrinsics read: what each does, by name. Those of the vector
// extensions only compute, but for the few that touch the thread's
// floating-point environment; an extension's intrinsics that wait
// (monitor and mwait, umwait and tpause) or read the CPU or a segment
// base are on no list, and refuse.
enum class Intrinsic { Computes, FloatEnvironment, Cpu, Unknown };

Intrinsic intrinsicReading(StringRef n) {
    static const llvm::StringSet<> pure = {
        "expect",          "assume",          "prefetch",      "invariant.start", "invariant.end",
        "lifetime.start",  "lifetime.end",    "ctpop",         "ctlz",            "cttz",
        "bswap",           "bitreverse",      "fshl",          "fshr",            "is.constant",
        "objectsize",      "donothing",       "x86.rdtsc",     "x86.sse2.pause",  "x86.sse2.mfence",
        "x86.sse2.lfence", "x86.sse.sfence",  "x86.pclmulqdq", "aarch64.isb",     "aarch64.dmb",
        "aarch64.dsb"};
    if (pure.contains(n)) return Intrinsic::Computes;
    if (n == "x86.sse.ldmxcsr" || n == "x86.sse.stmxcsr") return Intrinsic::FloatEnvironment;
    if (n == "x86.rdtscp" || n == "x86.rdpid") return Intrinsic::Cpu;
    for (StringRef p : {"vector.", "x86.sse.", "x86.sse2.", "x86.ssse3.", "x86.sse41.", "x86.sse42.", "x86.avx.",
                        "x86.avx2.", "x86.avx512.", "x86.bmi.", "x86.fma.", "x86.aesni.", "x86.sha", "x86.pclmulqdq.",
                        "aarch64.neon.", "aarch64.crc32"})
        if (n.starts_with(p)) return Intrinsic::Computes;
    return Intrinsic::Unknown;
}

// The type an atomic access reads or writes; null for a plain access and
// a fence.
Type atomicType(Operation *op) {
    if (auto ld = dyn_cast<cir::LoadOp>(op)) return ld.getMemOrder() ? ld.getType() : Type();
    if (auto st = dyn_cast<cir::StoreOp>(op)) return st.getMemOrder() ? st.getValue().getType() : Type();
    if (auto c = dyn_cast<cir::AtomicCmpXchgOp>(op)) return c.getExpected().getType();
    if (auto x = dyn_cast<cir::AtomicXchgOp>(op)) return x.getVal().getType();
    if (auto f = dyn_cast<cir::AtomicFetchOp>(op)) return f.getVal().getType();
    return Type();
}

// An atomic access wider than the processor's word is a call of libatomic
// unless the function is compiled for a double-width compare-and-swap
// (-mcx16): libatomic picks its lock-free form when the program starts, if
// the processor has one, and takes a lock otherwise.
std::optional<std::string> wideAtomic(Operation *op) {
    Type t = atomicType(op);
    if (!t || isa<cir::BoolType, cir::PointerType, cir::SingleType, cir::DoubleType>(t)) return std::nullopt;
    if (auto i = dyn_cast<cir::IntType>(t); i && i.getWidth() <= 64) return std::nullopt;
    if (!op->getParentOfType<ModuleOp>()) return std::nullopt;
    const uint64_t bits = DataLayout::closest(op).getTypeSizeInBits(t).getFixedValue();
    if (bits <= 64) return std::nullopt;
    if (bits <= 128)
        if (auto f = op->getParentOfType<cir::FuncOp>())
            if (auto features = f->getAttrOfType<StringAttr>("cir.target-features"))
                if (features.getValue().contains("+cx16") || features.getValue().contains("+lse")) return std::nullopt;
    return "accesses " + std::to_string(bits / 8) +
           " bytes atomically, which without a double-width compare-and-swap (-mcx16) is a call of libatomic, which "
           "may take a lock";
}

// A pointer into a segment, or any address space of the target's: %fs
// holds the thread's own storage.
bool inTargetAddressSpace(Type t) {
    auto p = dyn_cast<cir::PointerType>(t);
    if (!p) return false;
    auto space = dyn_cast_or_null<cir::TargetAddressSpaceAttr>(Attribute(p.getAddrSpace()));
    return space && space.getValue() != 0;
}

// What inline assembly made only of instructions the passes read hands
// back: a value it was handed (an output tied to an input), or the
// time-stamp counter. Any other output is whatever its register held, and
// an operand bound to the stack's or the frame's register is that
// register.
std::optional<std::string> assemblyTellsThread(cir::InlineAsmOp op) {
    StringRef text = op.getAsmString();
    if (!onlyNonBlockingInstructions(text) || text.contains("rdtscp"))
        return std::nullopt;  // the caller's own refusal
    llvm::SmallVector<StringRef, 8> parts;
    op.getConstraints().split(parts, ',', -1, /*KeepEmpty=*/false);
    unsigned outputs = 0;
    llvm::SmallVector<StringRef, 4> written;
    llvm::SmallVector<bool, 4> tied;
    for (StringRef c : parts) {
        if (c.starts_with("~")) continue;
        for (StringRef r : {"{rsp}", "{esp}", "{sp}", "{rbp}", "{ebp}", "{x29}", "{fp}", "{x18}", "{tp}"})
            if (c.contains(r)) return "inline assembly reads the register " + r.str();
        if (c.starts_with("=")) {
            // One written through memory is not a register's old value.
            if (c.contains('*')) continue;
            written.push_back(c);
            tied.push_back(false);
            ++outputs;
            continue;
        }
        unsigned at = 0;
        if (!c.getAsInteger(10, at) && at < tied.size()) tied[at] = true;
    }
    for (unsigned i = 0; i < outputs; ++i) {
        if (tied[i]) continue;
        // rdtsc writes these two.
        if (text.contains("rdtsc") && (written[i].contains("{ax}") || written[i].contains("{dx}"))) continue;
        return std::string("inline assembly hands out a register it does not write");
    }
    return std::nullopt;
}

} // namespace

namespace mlir::wtc {

OpFacts readingOf(StringRef name) {
    auto it = table().find(name);
    return it == table().end() ? OpFacts{} : it->second;
}

std::optional<std::string> mayBlock(Operation *op) {
    const StringRef name = op->getName().getStringRef();
    if (!name.starts_with("cir.")) return std::nullopt;
    const OpFacts f = readingOf(name);
    switch (f.reading) {
    case OpReading::Unknown:
        return ("runs " + name + ", which is not on the list of operations read here, so it is counted as blocking")
            .str();
    case OpReading::NotRead:
        return ("runs " + name + " (" + f.why + "), so it is counted as blocking").str();
    case OpReading::Atomic:
        return wideAtomic(op);
    case OpReading::Contents:
        if (auto in = dyn_cast<cir::LLVMIntrinsicCallOp>(op))
            if (intrinsicReading(in.getIntrinsicName()) == Intrinsic::Unknown)
                return "runs the intrinsic " + in.getIntrinsicName().str() +
                       ", which is not on the list of those read here, so it is counted as blocking";
        return std::nullopt;
    case OpReading::Value:
    case OpReading::Plain:
    case OpReading::Float:
    case OpReading::Thread:
        return std::nullopt;
    }
    return std::nullopt;
}

bool isFloatArithmetic(Operation *op) {
    const OpReading r = readingOf(op->getName().getStringRef()).reading;
    if (r == OpReading::Float) return true;
    auto c = dyn_cast<cir::CastOp>(op);
    if (!c) return false;
    switch (c.getKind()) {
    case cir::CastKind::int_to_float:
    case cir::CastKind::float_to_int:
    case cir::CastKind::floating:
    case cir::CastKind::float_complex:
    case cir::CastKind::float_complex_to_int_complex:
    case cir::CastKind::int_complex_to_float_complex:
        return true;
    default:
        return false;
    }
}

std::optional<std::string> tellsThread(Operation *op) {
    const OpFacts f = readingOf(op->getName().getStringRef());
    if (f.reading == OpReading::Thread) return f.why.str();
    if (llvm::any_of(op->getOperandTypes(), inTargetAddressSpace) ||
        llvm::any_of(op->getResultTypes(), inTargetAddressSpace))
        return std::string("it reaches memory through a segment (an address space of the target's)");
    if (auto gg = dyn_cast<cir::GetGlobalOp>(op)) {
        auto module = op->getParentOfType<ModuleOp>();
        auto g = module ? module.lookupSymbol<cir::GlobalOp>(gg.getName()) : cir::GlobalOp();
        if (gg.getTls() || (g && g.getTlsModel()))
            return "it reads the thread-local " + llvm::demangle(gg.getName().str());
        return std::nullopt;
    }
    if (auto a = dyn_cast<cir::InlineAsmOp>(op)) return assemblyTellsThread(a);
    if (auto in = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
        const Intrinsic i = intrinsicReading(in.getIntrinsicName());
        if (i == Intrinsic::Cpu) return "it reads which CPU it runs on (" + in.getIntrinsicName().str() + ")";
        if (i == Intrinsic::FloatEnvironment)
            return "it touches the thread's floating-point environment (" + in.getIntrinsicName().str() + ")";
        return std::nullopt;
    }
    if (auto t = dyn_cast<cir::ThrowOp>(op); t && t.rethrows()) {
        // One written in a handler of its own function throws again what
        // that handler caught.
        for (Operation *p = op; p && !isa<cir::FuncOp>(p); p = p->getParentOp())
            if (auto tr = dyn_cast_or_null<cir::TryOp>(p->getParentOp()))
                if (p->getParentRegion() != &tr->getRegion(0)) return std::nullopt;
        return std::string("it throws again the exception its thread is handling");
    }
    if (op->hasAttr("fenv"))
        return std::string("it computes in floating point under the thread's own rounding mode and exception flags "
                           "(built with -frounding-math, strict exceptions or FENV_ACCESS)");
    return std::nullopt;
}

} // namespace mlir::wtc

namespace {

// Prints the list for the operations the dialect registers: what a test
// holds it to.
class OpListPass : public PassWrapper<OpListPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(OpListPass)

    StringRef getArgument() const final { return "wtc-op-list"; }
    StringRef getDescription() const final {
        return "Print how the passes read each operation ClangIR registers, one that is on no list last";
    }
    void getDependentDialects(DialectRegistry &registry) const override { registry.insert<cir::CIRDialect>(); }

    void runOnOperation() override {
        static const char *const words[] = {"value", "plain", "floating point", "atomic", "by its contents",
                                            "tells the thread", "not read", "NOT ON THE LIST"};
        std::vector<StringRef> by[8];
        for (RegisteredOperationName n : getContext().getRegisteredOperations())
            if (n.getDialectNamespace() == "cir")
                by[static_cast<unsigned>(readingOf(n.getStringRef()).reading)].push_back(n.getStringRef());
        for (unsigned i = 0; i < 8; ++i) {
            std::sort(by[i].begin(), by[i].end());
            llvm::outs() << words[i] << ": " << by[i].size() << "\n";
            for (StringRef n : by[i]) llvm::outs() << "  " << words[i] << " " << n << "\n";
        }
        markAllAnalysesPreserved();
    }
};

} // namespace

namespace mlir::wtc {
void registerWTCOpListPass() { PassRegistration<OpListPass>(); }
} // namespace mlir::wtc
