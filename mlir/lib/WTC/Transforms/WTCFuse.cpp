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
#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCAttrs.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "llvm/Demangle/Demangle.h"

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
    {"quick_exit", "wtc_fuse_quick_exit"},
    {"err", "wtc_fuse_err"},
    {"errx", "wtc_fuse_errx"},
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

// By their arguments these may have a signal sent to one thread. Unlike those
// above they are not judged for whether they wait.
constexpr std::pair<llvm::StringLiteral, llvm::StringLiteral> kMayAim[] = {
    {"fcntl", "wtc_fuse_fcntl"},
    {"fcntl64", "wtc_fuse_fcntl"},
    {"timer_create", "wtc_fuse_timer_create"},
    {"syscall", "wtc_fuse_syscall"},
};

// Whether that is a function of the C++ library's that waits for nobody. A
// stream may read from a pipe, and be opened, by its constructor too, where
// nobody is at the other end yet.
bool cxxDoesNotWait(StringRef n) {
    static constexpr StringRef waits[] = {"wait", "join", "sleep", "futex", "basic_filebuf", "basic_ifstream", "basic_ofstream", "basic_fstream", "lsEPSt15basic_streambuf",
                                          "__basic_fileIcE4open", "__basic_fileIcE6xsgetn"};
    // To make a file's buffer and to close it opens nothing.
    if (n.starts_with("_ZNSt13basic_filebuf") && (n.contains("EEC") || n.contains("EED") || n.contains("EE5close"))) return true;
    if (llvm::any_of(waits, [&](StringRef w) { return n.contains(w); })) return false;
    // new and delete; what throws; the nodes of a tree; hashes and numbers.
    static constexpr StringRef parts[] = {"__throw_", "_Rb_tree_", "_Hash_bytes", "_Fnv_hash_bytes", "to_chars", "from_chars",
                                          "_exception", "terminate", "new_handler"};
    if (n.starts_with("_Zn") || n.starts_with("_Zd") || (n.starts_with("_ZSt") && llvm::any_of(parts, [&](StringRef p) { return n.contains(p); })))
        return true;
    // Output, strings, allocators, and the namespaces of the runtime.
    static constexpr StringRef begins[] = {"_ZStls", "_ZSt16__ostream_insert", "_ZSt4endl", "_ZSt4ends", "_ZSt5flush", "_ZNSo", "_ZNKSo",
                                           "_ZNSs",  "_ZNKSs", "_ZNSa", "_ZNKSa", "_ZN10__cxxabiv1", "_ZNK10__cxxabiv1", "_ZN9__gnu_cxx"};
    if (llvm::any_of(begins, [&](StringRef b) { return n.starts_with(b); })) return true;
    if (!n.consume_front("_ZNSt") && !n.consume_front("_ZNKSt")) return false;
    n.consume_front("7__cxx11");
    static constexpr StringRef classes[] = {
        "12basic_string", "18basic_stringstream", "19basic_ostringstream", "19basic_istringstream", "15basic_stringbuf", "13basic_ostream",
        "6locale", "8ios_base", "9basic_ios", "12__basic_file", "8__detail", "15__exception_ptr", "6chrono", "3_V2", "6thread", "18condition_variable",
        "9exception", "13runtime_error", "11logic_error", "12out_of_range", "16invalid_argument", "12length_error", "12domain_error",
        "11range_error", "14overflow_error", "15underflow_error", "12system_error", "9bad_alloc", "20bad_array_new_length", "8bad_cast",
        "10bad_typeid", "13bad_exception", "17bad_function_call", "12bad_weak_ptr"};
    return llvm::any_of(classes, [&](StringRef c) { return n.starts_with(c); });
}

// The consumer makes a call of a library's that may wait on its own thread, for
// its producer may be who ends the wait. The wait is seldom written on the
// tin, so it is the ones that do not wait that are named: a name left out costs
// the gain, not the program. Output counts as one of them. What the program
// links besides is not judged here (docs/fuse.md).
bool mayWait(cir::CallOp call, cir::FuncOp f) {
    StringRef n = f.getSymName();
    if ((!f.getBody().empty() && !cir::isAvailableExternallyLinkage(f.getLinkage())) || !certainlyLibrary(f)) return false;
    if (n.starts_with("_Z")) return !cxxDoesNotWait(n);
    // The headers' other names of a function: checked, by a standard, for
    // files of any size.
    if (n.consume_front("__")) {
        n.consume_front("isoc99_") || n.consume_front("isoc23_");
        n.consume_back("_chk");
    }
    n.consume_back("64");
    if (n == "fcntl") {
        // Only F_SETLKW and F_OFD_SETLKW do.
        Value how = call.getArgOperands().size() > 1 ? call.getArgOperands()[1] : Value();
        while (auto c = how ? how.getDefiningOp<cir::CastOp>() : cir::CastOp()) how = c.getSrc();
        auto c = how ? how.getDefiningOp<cir::ConstantOp>() : cir::ConstantOp();
        auto k = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
        return !k || k.getSInt() == 7 || k.getSInt() == 38;
    }
    static constexpr StringRef waits[] = {"wait", "join", "scanf", "sleep", "pause", "suspend"};
    if (n != "sscanf" && n != "vsscanf" && llvm::any_of(waits, [&](StringRef w) { return n.contains(w); })) return true;
    // By how they begin.
    static constexpr StringRef families[] = {
        "str",   "mem",   "wcs",    "wmem",  "is",    "isw",     "to",      "pthread_", "sched_", "sig",    "sem_",   "mtx_",
        "cnd_",  "tss_",  "thrd_",  "get",   "set",   "clock",   "inet_",   "timer_",   "timerfd_", "epoll_", "inotify_", "cxa_",
        "ctype_", "dl",   "exec",   "posix_mem", "posix_fa", "posix_spawn_", "posix_spawnattr", "shm_", "sem", "shm",  "backtrace", "feature", "llvm"};
    static constexpr StringRef notSo[] = {"getaddrinfo", "gethost", "getnameinfo", "getline", "getdelim", "getc", "getwc", "getwchar",
                                          "getchar", "gets", "getpass", "getrandom", "getserv", "getpw", "getgr", "semop", "semtimedop",
                                          "getmsg", "getpmsg", "getnet", "getproto", "dlopen", "dlmopen"};
    const bool other = llvm::any_of(notSo, [&](StringRef w) { return n.starts_with(w); });
    if (!other && llvm::any_of(families, [&](StringRef w) { return n.starts_with(w); })) return false;
    // Those of arithmetic, for each type.
    static const llvm::StringSet<> arithmetic = {
        "sin",   "cos",   "tan",    "asin",   "acos",  "atan",  "atan2", "sinh",  "cosh",   "tanh",   "asinh",     "acosh",   "atanh",
        "exp",   "exp2",  "exp10",  "expm1",  "log",   "log2",  "log10", "log1p", "pow",    "sqrt",   "cbrt",      "hypot",   "erf",
        "erfc",  "tgamma", "lgamma", "fmod",  "remainder", "remquo", "floor", "ceil", "trunc", "round", "lround",   "llround", "rint",
        "lrint", "llrint", "nearbyint", "fabs", "fmax", "fmin", "fdim",  "fma",   "copysign", "ldexp", "frexp",    "modf",    "scalbn",
        "scalbln", "ilogb", "logb", "nan",    "nextafter", "nexttoward", "sincos", "roundeven"};
    if (arithmetic.contains(n) || ((n.ends_with("f") || n.ends_with("l")) && arithmetic.contains(n.drop_back()))) return false;
    static const llvm::StringSet<> others = {
        // Memory, numbers, sorting.
        "malloc", "calloc", "realloc", "reallocarray", "free", "cfree", "aligned_alloc", "valloc", "memalign", "mallopt", "mallinfo",
        "mallinfo2", "malloc_trim", "malloc_usable_size", "mmap", "mremap", "munmap", "madvise", "mprotect", "mlock", "mlock2", "mlockall",
        "munlock", "munlockall", "mincore", "sbrk", "brk", "alloca", "atoi", "atol", "atoll", "atof", "abs", "labs", "llabs", "div", "ldiv",
        "lldiv", "rand", "srand", "rand_r", "random", "srandom", "drand48", "erand48", "lrand48", "nrand48", "mrand48", "srand48", "qsort",
        "qsort_r", "bsearch", "htonl", "htons", "ntohl", "ntohs", "ffs", "ffsl", "ffsll", "bcmp", "bcopy", "bzero", "index", "rindex",
        "wctob", "btowc", "mbrtowc", "wcrtomb", "mbtowc", "wctomb", "mbstowcs", "mbsrtowcs", "mbrlen", "mblen", "stpcpy", "stpncpy",
        "fegetround", "fesetround", "feclearexcept", "feraiseexcept", "fetestexcept", "fegetenv", "fesetenv", "feholdexcept", "feupdateenv",
        // The time, the process, its environment, its end.
        "time", "times", "mktime", "timegm", "localtime", "localtime_r", "gmtime", "gmtime_r", "ctime", "ctime_r", "asctime", "asctime_r",
        "difftime", "ftime", "tzset", "times", "nice", "uname", "sysconf", "pathconf", "confstr", "secure_getenv", "putenv", "unsetenv",
        "clearenv", "localeconv", "newlocale", "uselocale", "freelocale", "duplocale", "abort", "exit", "_exit", "_Exit", "quick_exit",
        "atexit", "at_quick_exit", "on_exit", "err", "errx", "verr", "verrx", "warn", "warnx", "error", "kill", "raise", "tgkill", "alarm",
        "ualarm", "prctl", "personality", "umask", "fork", "longjmp", "siglongjmp", "_longjmp", "setjmp", "syslog", "openlog", "closelog",
        "syscall", "sysinfo", "psignal", "assert_fail", "assert_perror_fail", "assert", "errno_location", "h_errno_location",
        "stack_chk_fail", "once_proxy", "libc_current_sigrtmin", "libc_current_sigrtmax", "libc_start_main", "register_atfork",
        "gxx_personality_v0", "dso_handle", "fdelt", "sysv_signal", "bsd_signal", "gmon_start", "call_tls_dtors", "tls_get_addr",
        "_Unwind_Resume", "_Unwind_Backtrace", "_Unwind_GetIP", "_Unwind_GetIPInfo", "hash_string",
        // Output, and what is done with files and sockets besides reading.
        "printf", "fprintf", "dprintf", "vprintf", "vfprintf", "vdprintf", "sprintf", "snprintf", "vsprintf", "vsnprintf", "asprintf",
        "vasprintf", "wprintf", "fwprintf", "swprintf", "vswprintf", "sscanf", "vsscanf", "puts", "fputs", "fputs_unlocked", "putc",
        "putc_unlocked", "putchar", "putchar_unlocked", "fputc", "fputc_unlocked", "putw", "fputwc", "putwc", "putwchar", "fputws",
        "overflow", "ungetc", "perror", "fwrite", "fwrite_unlocked", "fflush", "fflush_unlocked", "fflush_all", "write", "writev", "pwrite",
        "pwritev", "send", "sendto", "sendmsg", "sendmmsg", "eventfd_write", "fsync", "fdatasync", "msync", "sync", "syncfs", "fallocate",
        "ftruncate", "truncate", "fclose", "fileno", "fileno_unlocked", "feof", "feof_unlocked", "ferror", "ferror_unlocked",
        "clearerr", "rewind", "fseek", "fseeko", "ftell", "ftello", "fsetpos", "fgetpos", "lseek", "fmemopen", "open_memstream", "tmpfile",
        "tmpnam", "mkstemp", "mkdtemp", "stat", "fstat", "lstat", "fstatat", "xstat", "fxstat", "lxstat", "fxstatat", "statx", "statvfs",
        "fstatvfs", "statfs", "access", "faccessat", "chmod", "fchmod", "chown", "fchown", "rename", "renameat", "remove", "unlink",
        "unlinkat", "link", "symlink", "readlink", "realpath", "mkdir", "mkdirat", "rmdir", "chdir", "basename", "dirname", "opendir",
        "readdir", "closedir", "utimensat", "futimens", "dup", "dup2", "dup3", "pipe", "pipe2", "socket", "socketpair", "bind", "listen",
        "shutdown", "eventfd", "signalfd", "memfd_create", "isatty", "ttyname", "fopencookie", "freeaddrinfo", "gai_strerror",
        "if_nametoindex", "if_indextoname", "cmsg_nxthdr"};
    return !others.contains(n);
}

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
                if (auto f = dyn_cast<cir::FuncOp>(call)) {
                    b.setInsertionPointToStart(&f.getBody().front());
                    cir::CallOp::create(b, loc, declare("wtc_fuse_deep", cir::FuncType::get({}, nothing)), Type{}, ValueRange{});
                }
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
        // What the C++ library has compiled of its templates comes with a
        // body, for the optimiser, and the linker takes the library's, in which
        // nothing of ours is. Take the one that is here, for the whole program:
        // it may compare the address of one.
        module.walk([](cir::FuncOp f) {
            if (!f.getBody().empty() && cir::isAvailableExternallyLinkage(f.getLinkage()) && f.getSymName().starts_with("_Z"))
                f.setLinkage(cir::GlobalLinkageKind::LinkOnceODRLinkage);
        });
        llvm::StringSet<> renamed, said;
        for (auto [from, to] : kRenamed) renamed.insert(from);
        module.walk([&](cir::CallOp c) {
            cir::FuncOp f = lookupCallee(c);
            // A stream buffer's own functions ask a virtual one for more: a
            // file's, which reads. Those that write do not wait.
            if (auto in = c->getParentOfType<cir::FuncOp>(); !f && c.isIndirect() && in.getSymName().starts_with("_ZNSt15basic_streambuf") &&
                !in.getSymName().contains("5sput") && !in.getSymName().contains("7pubsync")) {
                OpBuilder b(c);
                cir::CallOp::create(b, c.getLoc(), declare("wtc_fuse_outside", cir::FuncType::get({}, nothing)), Type{}, ValueRange{});
                return;
            }
            if (!f || renamed.contains(f.getSymName()) || f.getSymName().starts_with("wtc_fuse_") || !mayWait(c, f)) return;
            OpBuilder b(c);
            cir::CallOp::create(b, c.getLoc(), declare("wtc_fuse_outside", cir::FuncType::get({}, nothing)), Type{}, ValueRange{});
            // In a consumer those are refused, and every program has a join.
            const StringRef n = f.getSymName();
            if (!n.contains("join") && !n.contains("cond") && said.insert(n).second)
                c.emitRemark() << "wtc: fuse: " << llvm::demangle(n.str()) << " may wait; a consumer that comes to it goes to its own thread first";
        });
        for (auto [from, to] : llvm::concat<const std::pair<llvm::StringLiteral, llvm::StringLiteral>>(kRenamed, kMayAim)) {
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
