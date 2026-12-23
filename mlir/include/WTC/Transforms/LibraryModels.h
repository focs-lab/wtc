#ifndef WTC_TRANSFORMS_LIBRARYMODELS_H
#define WTC_TRANSFORMS_LIBRARYMODELS_H

// What the code the pass does not see is taken to do: the audited list of
// the C library's and libstdc++'s functions (docs/lifting.md,
// "Assumptions"), the formats they read, the system's headers and the
// lifted runtime's, as the inclusion-based points-to sets (PointsTo.h)
// read them.

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Location.h"
#include "mlir/IR/Value.h"

#include "llvm/ADT/StringMap.h"

#include <optional>
#include <string>

namespace mlir::wtc {

// What a library function with no body here does with the pointers it is
// handed. The list is deny-by-default: a function not on it, and any
// function of the list's name that a linked file defines (the program's
// own sem_* of another file, say), may keep or hand on what it is
// handed, and what it returns is the outside's. Each entry says what the
// C library or libstdc++ does with its pointers, and nothing more is
// assumed of it.
enum class Lib {
    Unknown,
    Fresh,      // returns new storage, keeps nothing (malloc, fopen)
    Inert,      // reads and writes what it is handed, keeps nothing, hands nothing back
    FirstArg,   // as Inert, and returns its first argument (memset, strchr)
    Copy,       // copies the second argument's memory into the first's, returns the first
    EndPtr,     // strto*: stores into *arg1 a pointer into arg0, and returns the number arg0 holds
    FromString, // ato*: returns the number its argument's memory holds
    PutValue,   // putchar, putc, fputc: writes argument `arg` itself to a file
    Insert,     // a stream insertion: writes argument 1, and what it points to, to a stream
    Structure,  // links its arguments' memory into each other (libstdc++'s tree and list nodes, strings)
    Print,      // formats its variadic arguments into a file: what it formats reaches the outside
    PrintTo,    // formats them into the memory of its first argument
    Scan,       // parses a file into what its variadic arguments point to
    ScanFrom,   // parses its first argument's memory into them
    WriteOut,   // writes the memory of argument `arg` to a file (write, fwrite, puts)
    ReadIn,     // reads a file into the memory of argument `arg` (read, fread, fgets)
    Callback,   // registers a function, called later with argument `arg` as parameter `param`
    ThreadStart,
    ThreadJoin,  // pthread_join: stores a thread's result into *arg1
    ThreadExit,  // pthread_exit: the argument is the thread's result
};

struct LibModel {
    Lib kind = Lib::Unknown;
    unsigned fn = 0, arg = 0, param = 0;  // Callback; WriteOut and ReadIn use `arg`; formats use `arg` for the format
    bool hasArg = false;
};

// The model of a function with no body here, by its name; Lib::Unknown
// when it is not on the list. The caller checks that no linked file
// defines a function of that name.
LibModel libraryModel(cir::FuncOp g);
// Whether a function only declared here is the library's whatever the other
// files of the program define: a system header declares it, or its name is
// one no program may define (the implementation's, the C library's of the
// language standards). An `lseek` or `rte_free` the program declares itself
// may be its own.
bool certainlyLibrary(cir::FuncOp g);
// Whether a library may call a function the program defines, by its name: one
// the language lets a program replace (operator new), or one defined in the
// place of a library's own.
bool replacesLibrarys(cir::FuncOp g);

// Whether an operation comes from the system's headers (the C library's,
// libstdc++'s, the compiler's own).
bool systemCode(Location loc);

// The string a format argument names, when it is a literal of the module.
std::optional<std::string> literalString(Value v);

// What each conversion of a printf or scanf format consumes: 's' for a
// string (its memory), 'v' for a value (a number, a pointer printed with
// %p), 'n' for a count written back, in order; nothing when the format is
// not a literal.
std::optional<std::string> conversions(Value fmt);

// An alias's aliasee, as a call of it runs (lookupCallee); a weak alias
// stays itself, the link may replace it.
cir::FuncOp throughAliases(ModuleOp module, cir::FuncOp f);

// The functions of the lifted runtime, by where they are defined: the
// shim's lifted.hpp, queue.hpp, bounded.hpp and c_queue.h, and
// runtime/*.hpp, in the directories wtc's own headers are (a shim
// directory holds lifted.hpp, its sibling runtime/ the rings). Never by a
// function's name, which a program may use; the caller checks that no
// linked file defines it.
class RuntimeFiles {
public:
    bool contains(Operation *op);

private:
    llvm::StringMap<bool> files;
};

}  // namespace mlir::wtc

#endif
