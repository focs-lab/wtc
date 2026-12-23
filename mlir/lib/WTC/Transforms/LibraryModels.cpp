#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/Utils.h"

#include "mlir/IR/SymbolTable.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"

#include <cstring>

using namespace mlir;

namespace mlir::wtc {

LibModel libraryModel(cir::FuncOp g) {
    const StringRef n = g.getSymName();
    LibModel m;
    auto is = [&](std::initializer_list<const char *> names) {
        for (const char *x : names)
            if (n == x) return true;
        return false;
    };
    auto kind = [&](Lib k, unsigned arg = 0) {
        m.kind = k;
        m.arg = arg;
        return m;
    };
    auto callback = [&](unsigned fn, std::optional<unsigned> arg, unsigned param = 0) {
        m.kind = Lib::Callback;
        m.fn = fn;
        m.hasArg = arg.has_value();
        m.arg = arg.value_or(0);
        m.param = param;
        return m;
    };
    // Threads and exit handlers: the callback has the argument as a
    // parameter (on_exit's second, after the exit status).
    if (n == "pthread_create") return callback(2, 3);
    if (is({"__cxa_atexit", "__cxa_thread_atexit", "__cxa_thread_atexit_impl"})) return callback(0, 1);
    if (n == "on_exit") return callback(0, 1, 1);
    if (is({"atexit", "at_quick_exit"})) return callback(0, std::nullopt);
    if (n == "pthread_once") return callback(1, std::nullopt);
    if (n == "pthread_join") return kind(Lib::ThreadJoin);
    if (n == "pthread_exit") return kind(Lib::ThreadExit);
    if (n == "_ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE")
        return kind(Lib::ThreadStart);
    // DPDK's ring, stack and mempool constructors register what they make
    // by its name, and rte_ring_lookup and the like find it from any file:
    // it is the outside's.
    if (is({"rte_ring_create", "rte_ring_create_elem", "rte_stack_create", "rte_mempool_create",
            "rte_mempool_create_empty", "rte_pktmbuf_pool_create", "rte_pktmbuf_pool_create_by_ops",
            "rte_pktmbuf_pool_create_extbuf"}))
        return m;
    // Fresh storage.
    if (isAllocator(g) || is({"__cxa_allocate_exception", "fopen", "fdopen", "tmpfile", "__errno_location",
                              "__ctype_b_loc", "__ctype_tolower_loc", "__ctype_toupper_loc", "strerror", "getenv"}))
        return kind(Lib::Fresh);
    if (is({"strdup", "strndup"})) return kind(Lib::Copy);  // the copy's memory is the argument's
    // Memory and strings.
    if (is({"memcpy", "memmove", "strcpy", "strncpy", "strcat", "strncat", "stpcpy", "__memcpy_chk",
            "__memmove_chk", "__strcpy_chk", "__strcat_chk"}))
        return kind(Lib::Copy);
    if (is({"memset", "__memset_chk", "strchr", "strrchr", "strstr", "memchr", "strpbrk", "realloc"}))
        return kind(Lib::FirstArg);
    if (is({"atoi", "atol", "atoll", "atof"})) return kind(Lib::FromString);
    if (is({"putchar"})) return kind(Lib::PutValue, 0);
    if (is({"putc", "fputc"})) return kind(Lib::PutValue, 0);
    if (is({"strtol", "strtoul", "strtoll", "strtoull", "strtod", "strtof", "strtold", "__isoc23_strtol",
            "__isoc23_strtoul", "__isoc23_strtoll", "__isoc23_strtoull"}))
        return kind(Lib::EndPtr);
    // Formatted input and output, and files.
    if (n == "printf" || n == "vprintf") return kind(Lib::Print, 0);
    if (is({"fprintf", "dprintf", "__printf_chk"})) return kind(Lib::Print, 1);
    if (n == "__fprintf_chk") return kind(Lib::Print, 2);
    if (n == "sprintf") return kind(Lib::PrintTo, 1);
    if (n == "snprintf") return kind(Lib::PrintTo, 2);
    if (n == "__sprintf_chk") return kind(Lib::PrintTo, 3);
    if (n == "__snprintf_chk") return kind(Lib::PrintTo, 4);
    if (is({"scanf", "__isoc99_scanf", "__isoc23_scanf"})) return kind(Lib::Scan, 0);
    if (is({"fscanf", "__isoc99_fscanf", "__isoc23_fscanf"})) return kind(Lib::Scan, 1);
    if (is({"sscanf", "__isoc99_sscanf", "__isoc23_sscanf"})) return kind(Lib::ScanFrom, 1);
    if (is({"puts", "fputs", "perror"})) return kind(Lib::WriteOut, 0);
    if (is({"fwrite"})) return kind(Lib::WriteOut, 0);
    if (is({"write"})) return kind(Lib::WriteOut, 1);
    if (is({"read", "fgets"})) return kind(Lib::ReadIn, n == "read" ? 1 : 0);
    if (is({"fread"})) return kind(Lib::ReadIn, 0);
    // libstdc++'s strings and node-based containers link and copy the
    // memory of their arguments; its streams format what they are handed.
    if (n.starts_with("_ZNSt7__cxx1112basic_string") || n.starts_with("_ZNKSt7__cxx1112basic_string") ||
        n.starts_with("_ZSt29_Rb_tree_insert_and_rebalance") || n.starts_with("_ZSt28_Rb_tree_rebalance_for_erase") ||
        n.starts_with("_ZSt18_Rb_tree_increment") || n.starts_with("_ZSt18_Rb_tree_decrement") ||
        n.starts_with("_ZNSt8__detail15_List_node_base"))
        return kind(Lib::Structure);
    if (n.starts_with("_ZNSolsE") || n.starts_with("_ZStlsISt11char_traitsIcEERSt13basic_ostreamIcT_ES5_") ||
        n == "_ZSt16__ostream_insertIcSt11char_traitsIcEERSt13basic_ostreamIT_T0_ES6_PKS3_l" ||
        n == "_ZNSo5writeEPKcl" || n == "_ZNSo3putEc" || n == "_ZNSo5flushEv")
        return kind(Lib::Insert);  // the stream, then what it writes
    // Functions that keep and hand back nothing of what they are handed.
    if (is({"free", "rte_free", "__cxa_free_exception", "memcmp", "strcmp", "strncmp", "strlen", "strnlen",
            "strcasecmp", "strncasecmp", "strspn", "strcspn", "fflush", "fclose", "fileno", "feof", "ferror", "open", "close", "lseek", "pipe", "unlink",
            "abort", "exit", "_exit", "quick_exit", "__assert_fail", "__stack_chk_fail", "time", "clock",
            "clock_gettime", "gettimeofday", "sleep", "usleep", "nanosleep", "sched_yield", "sched_getcpu",
            "sysconf", "get_nprocs", "getpid", "rand", "srand", "rand_r", "random", "srandom", "sqrt", "sqrtf",
            "pow", "exp", "log", "log2", "log10", "floor", "ceil", "fabs", "fmod", "sin", "cos", "abs", "labs",
            "llabs", "toupper", "tolower", "isalpha", "isdigit", "isspace", "isalnum", "isupper", "islower",
            "isprint", "isxdigit", "pthread_mutex_init", "pthread_mutex_lock", "pthread_mutex_trylock",
            "pthread_mutex_unlock", "pthread_mutex_destroy", "pthread_cond_init", "pthread_cond_wait",
            "pthread_cond_timedwait", "pthread_cond_clockwait", "pthread_cond_signal", "pthread_cond_broadcast", "pthread_cond_destroy",
            "pthread_mutexattr_init", "pthread_mutexattr_settype", "pthread_mutexattr_destroy",
            "pthread_attr_init", "pthread_attr_destroy", "pthread_attr_setdetachstate", "pthread_attr_setstacksize",
            "pthread_spin_init", "pthread_spin_lock", "pthread_spin_unlock", "pthread_spin_destroy",
            "pthread_rwlock_init", "pthread_rwlock_rdlock", "pthread_rwlock_wrlock", "pthread_rwlock_unlock",
            "pthread_rwlock_destroy", "pthread_barrier_init", "pthread_barrier_wait", "pthread_barrier_destroy",
            "pthread_self", "pthread_equal", "pthread_detach", "pthread_setaffinity_np", "pthread_getaffinity_np",
            "sem_init", "sem_wait", "sem_trywait", "sem_post", "sem_destroy", "sem_getvalue", "__cxa_guard_acquire",
            "__cxa_guard_release", "__cxa_guard_abort", "__cxa_pure_virtual", "__cxa_end_catch",
            "_Unwind_Resume", "__gxx_personality_v0",
            // libstdc++: condition variables, threads, time, the throw helpers.
            "_ZNSt18condition_variableC1Ev", "_ZNSt18condition_variableD1Ev",
            "_ZNSt18condition_variable10notify_oneEv", "_ZNSt18condition_variable10notify_allEv",
            "_ZNSt18condition_variable4waitERSt11unique_lockISt5mutexE", "_ZNSt6thread4joinEv",
            "_ZNSt6thread6detachEv", "_ZNSt6thread20hardware_concurrencyEv", "_ZNSt6thread6_StateD0Ev",
            "_ZNSt6thread6_StateD1Ev", "_ZNSt6thread6_StateD2Ev",
            "_ZSt9terminatev", "_ZNSt6chrono3_V212system_clock3nowEv", "_ZNSt6chrono3_V212steady_clock3nowEv",
            "_ZNSt8ios_base4InitC1Ev", "_ZNSt8ios_base4InitD1Ev", "_ZdlPv", "_ZdlPvm", "_ZdaPv", "_ZdaPvm",
            "_ZdlPvSt11align_val_t", "_ZdlPvmSt11align_val_t", "_ZdaPvSt11align_val_t", "_ZdaPvmSt11align_val_t",
            "_ZSt21__glibcxx_assert_failPKciS0_S0_", "_ZNSt9exceptionD2Ev", "_ZNSt9exceptionD1Ev"}) ||
        n.starts_with("_ZNSt11this_thread11__sleep_for") || n == "_ZSt11_Hash_bytesPKvmm" ||
        n.starts_with("_ZNKSt8__detail20_Prime_rehash_policy") ||
        (n.starts_with("_ZSt") && n.contains("__throw_") && !n.contains("system_error")))
        return kind(Lib::Inert);
    return m;
}

static bool standardName(StringRef n) {
    static const llvm::StringSet<> standard = {
        "abort", "abs", "aligned_alloc", "at_quick_exit", "atexit", "atof", "atoi", "atol", "atoll", "calloc", "ceil",
        "clock", "cos", "exit", "exp", "fabs", "fclose", "feof", "ferror", "fflush", "fgets", "floor", "fmod",
        "fopen", "fprintf", "fputc", "fputs", "fread", "free", "fscanf", "fwrite", "getenv", "isalnum", "isalpha",
        "isdigit", "islower", "isprint", "isspace", "isupper", "isxdigit", "labs", "llabs", "log", "log10", "log2",
        "malloc", "memchr", "memcmp", "memcpy", "memmove", "memset", "perror", "pow", "printf", "putc", "putchar",
        "puts", "quick_exit", "rand", "realloc", "scanf", "sin", "snprintf", "sprintf", "sqrt", "sqrtf", "srand",
        "sscanf", "strcat", "strchr", "strcmp", "strcpy", "strcspn", "strerror", "strlen", "strncat", "strncmp",
        "strncpy", "strpbrk", "strrchr", "strspn", "strstr", "strtod", "strtof", "strtol", "strtold", "strtoll",
        "strtoul", "strtoull", "time", "tmpfile", "tolower", "toupper", "vfprintf", "vprintf", "vsnprintf", "vsprintf"};
    return standard.contains(n);
}

bool replacesLibrarys(cir::FuncOp g) {
    const StringRef n = g.getSymName();
    return standardName(n) || n.starts_with("_Zn") || n.starts_with("_Zd") || libraryModel(g).kind != Lib::Unknown;
}

bool certainlyLibrary(cir::FuncOp g) {
    const StringRef n = g.getSymName();
    // Names in C++ begin with an underscore too: operator new and delete are
    // the implementation's, any other is judged by where it is declared, a
    // std:: template the program specialises included.
    const bool reserved = n.starts_with("_") && (!n.starts_with("_Z") || n.starts_with("_Zn") || n.starts_with("_Zd"));
    return reserved || standardName(n) || systemCode(g.getLoc());
}

// Whether an operation comes from the system's headers (the C library's,
// libstdc++'s, the compiler's own).
bool systemCode(Location loc) {
    while (auto f = dyn_cast<FusedLoc>(loc)) {
        if (f.getLocations().empty()) return false;
        loc = f.getLocations().front();
    }
    auto fl = dyn_cast<FileLineColLoc>(loc);
    if (!fl) return false;
    StringRef file = fl.getFilename().getValue();
    return file.starts_with("/usr/include/") || file.starts_with("/usr/lib/gcc/") ||
           file.starts_with("/usr/local/include/") || file.contains("/include/c++/") || file.contains("/lib/clang/");
}

// The string a format argument names, when it is a literal of the module.
std::optional<std::string> literalString(Value v) {
    v = traceToLocalRoot(v);
    auto gg = v.getDefiningOp<cir::GetGlobalOp>();
    if (!gg) return std::nullopt;
    auto g = SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
    if (!g || !g.getConstant() || !g.getInitialValue()) return std::nullopt;
    auto ca = dyn_cast<cir::ConstArrayAttr>(*g.getInitialValue());
    auto str = ca ? dyn_cast<StringAttr>(ca.getElts()) : StringAttr();
    if (!str) return std::nullopt;
    return str.getValue().str();
}

// What each conversion of a printf or scanf format consumes: 's' for a
// string (its memory), 'v' for a value (a number, a pointer printed with
// %p), 'n' for a count written back, in order; nothing when the format is
// not a literal.
std::optional<std::string> conversions(Value fmt) {
    auto f = literalString(fmt);
    if (!f) return std::nullopt;
    std::string out;
    for (size_t i = 0; i < f->size(); ++i) {
        if ((*f)[i] != '%') continue;
        ++i;
        if (i < f->size() && (*f)[i] == '%') continue;
        for (; i < f->size(); ++i) {
            const char ch = (*f)[i];
            if (ch == '*') {
                out += 'v';
                continue;
            }
            if (strchr("-+ #0123456789.'hlLqjztI", ch)) continue;
            if (ch == '[') {  // a scan set, read as a string
                while (i < f->size() && (*f)[i] != ']') ++i;
                out += 's';
            } else
                out += ch == 's' ? 's' : ch == 'n' ? 'n' : 'v';
            break;
        }
    }
    return out;
}

// An alias's aliasee, as a call of it runs (lookupCallee); a weak alias
// stays itself, the link may replace it.
cir::FuncOp throughAliases(ModuleOp module, cir::FuncOp f) {
    for (unsigned hop = 0; f && f.getAliasee() && !cir::isInterposableLinkage(f.getLinkage()) && hop < 8; ++hop)
        f = SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(module, f.getAliaseeAttr());
    return f;
}

bool RuntimeFiles::contains(Operation *op) {
    Location loc = op->getLoc();
    while (auto f = dyn_cast<FusedLoc>(loc)) {
        if (f.getLocations().empty()) return false;
        loc = f.getLocations().front();
    }
    auto fl = dyn_cast<FileLineColLoc>(loc);
    if (!fl) return false;
    StringRef file = fl.getFilename().getValue();
    auto [it, fresh] = files.try_emplace(file, false);
    if (!fresh) return it->second;
    llvm::SmallString<256> real;
    if (llvm::sys::fs::real_path(file, real)) return false;
    StringRef dir = llvm::sys::path::parent_path(real), base = llvm::sys::path::filename(real);
    auto exists = [](const llvm::Twine &p) { return llvm::sys::fs::exists(p); };
    bool yes = false;
    if (llvm::sys::path::filename(dir) == "shim" && exists(dir + "/lifted.hpp"))
        yes = base == "lifted.hpp" || base == "queue.hpp" || base == "bounded.hpp" || base == "c_queue.h";
    else if (llvm::sys::path::filename(dir) == "runtime" &&
             exists(llvm::sys::path::parent_path(dir) + "/shim/lifted.hpp"))
        yes = base.ends_with(".hpp");
    files[file] = yes;
    return yes;
}

}  // namespace mlir::wtc
