#ifndef WTC_TRANSFORMS_POINTSTO_H
#define WTC_TRANSFORMS_POINTSTO_H

// The points-to sets of a CIR module, by the inclusion-based solver of
// PointsToSolver.h. Nothing decides by them yet: `wtc-opt --wtc-points-to`
// prints them, for the tests.
//
// What the module's operations do with addresses becomes constraints:
//
//   - an alloca, a global, a function and a call of an allocator (one
//     heap object per call site) are objects; a typed object has one
//     location per scalar field. An array's elements are one, at the first
//     element's offsets, except in two kinds of array that keep them apart:
//     storage of bytes (up to 4096 bytes, cut into cells of a pointer's
//     size), in which the program may build objects whose members must
//     stay apart (std::function's buffer, an aligned buffer, an optional),
//     and a vtable's, a construction vtable's and a VTT's slots. A heap
//     object is typed by the one pointer type its result is cast to, as an
//     array of that type; storage cast to several types, or to none, has
//     one location. A union's bytes are one location, its members
//     overlapping each in its own layout;
//   - a load and a store of a scalar move it between a value and a field.
//     A record value (a struct loaded, passed or returned whole) is the
//     address of a temporary of its own type, written where the value is
//     made: loading one copies the fields into it, storing one copies them
//     out, extracting a member reads that field, and copies of the value
//     alias the one temporary, which is never written again;
//   - a member step, a base or derived class step, and a vptr's slot are
//     steps by their byte offsets; a stride of a typed pointer stays at its
//     element where the elements are one. A stride in an array that keeps
//     its elements apart may reach any of them, and, when the array begins
//     where an enclosing subobject does, any field of the largest such
//     subobject (a pointer to its first byte may have been formed from
//     it). A stride of a byte pointer anywhere else may reach any byte of
//     the object: when the function made that pointer from a pointer to
//     another type (a cast, container_of, offsetof arithmetic), through the
//     steps and local slots it went through since, the object collapses;
//     a byte pointer handed in (a parameter, a load of memory, a call's
//     result) holds every location of the object instead, which keeps its
//     fields apart. An integer made a pointer and a step into an
//     incomplete record collapse the object; a step out of an object
//     collapses it too, an object being a whole allocation;
//   - an integer made a pointer may be any byte of what the integer was
//     made from, and of any object whose address the module converts to an
//     integer anywhere (exposed, as C's provenance model has it): the
//     integer may hold a value the sets do not follow, parsed from text,
//     alone or mixed with a known address;
//   - cir.copy and memcpy copy byte by byte at the same offsets, from each
//     offset the source and the destination stand for (a pointer to an
//     element of unknown index may run on to the end of the object);
//   - an atomic update of a pointer in memory (fetch_add, fetch_and)
//     moves it as a byte pointer's stride does;
//   - casts, block arguments, yields, returns and the other operations
//     pass what their operands hold to their results;
//   - a call of a function with a body links arguments to parameters and
//     the return to the result; a call through a pointer, each function the
//     pointer may hold; a call of a function with no body here, what the
//     audited list (LibraryModels.h) says it does, in the direction it
//     does it.
//
// The code the pass does not see is the outside, in two parts: what it can
// name, a node (outside()), and what it makes, one location
// (outsideValues()), which every value it hands the module holds. A
// location the outside can name is read by it, so its contents are named
// too; it may be written with anything the outside makes, unless it is
// read-only (a global defined here that the front end marks constant, the
// C++ ABI's data declared here, a function); and the whole allocation it is
// in is named with it, a pointer into an allocation reaching all of it (a
// base's, by a static_cast to the derived class; a member's, by
// container_of). A function the outside can name may be called by it with
// what it makes, and what it returns is named. A load through what the
// outside makes gives what it makes, a store through it is named, and a
// call through it is a call of the outside. What a value of the outside's
// stands for, a location the module's code reaches or not, is always
// named, so these sets answer whether a location reaches the outside, not
// where the outside's values point. The named set is closed: what a named
// location holds, and every location of its allocation, are named too, so
// that a client asks only whether a location is in it; a client that reads
// a location's contents itself asks Solver::holds, which adds what was
// stored through "anything".
//
// The outside names, from the start (docs/lifting.md, condition (f)):
// the globals a linked file names, those only declared here (but the C++
// ABI's data), those in a section of their own or kept by llvm.used; the
// functions a linked file names, aliases included; main's parameters. It
// is handed the arguments of a call of a function with no body here that
// is not on the list, or that a linked file defines (the link may bind the
// call to that file's copy, a function with a body here included), of an
// indirect call whose callee may be the outside's, of a virtual call on an
// object that may have been built by the library (below), of inline
// assembly, and of any operation not modelled that takes an address; and a
// thrown exception. What any of these returns is what the outside makes,
// and storage a library function hands out as its own (fopen's FILE,
// getenv's string) is named. The lifted runtime's functions
// (LibraryModels.h) are one node apart from it: what any of them is
// handed, any may hand back.
//
// In C++, the object of a member function call and the base of a member
// step are filtered by the class: only a location where an object of the
// class may begin is passed on, by the layout of its object (the class or
// a class derived from it there, storage of bytes large enough, a union's
// member, an object of no known layout or the outside's), or because one
// may have been made there: a constructor of the class ran there, or a
// pointer to it was converted from a pointer to another type (a placement
// new-expression is such a conversion, and so is a cast of storage malloc
// returns, which the analysis cannot tell from a static_cast; storage
// reused, [basic.life]).
// Calling a member function on, or reaching a member through, storage that
// holds no object of the class is undefined behaviour ([class.mfct.non.static],
// [basic.lval]). Classes are compared by name, so that the record types a
// joined module keeps apart for one class are one class; a constructor's
// object is not filtered, a union, an empty class and an incomplete one
// never are, and nothing is filtered in C.
//
// A virtual call that may reach a function of a vtable only declared here
// goes to the module's functions only if every vptr it may read holds one
// vtable defined here and nothing else. Storage may hold objects of
// several classes over time, and a vptr that holds a declared vtable and a
// defined one may be storage reused for a library class as well as a
// derived object whose base's vtable was overwritten; the call is the
// outside's.

#include "WTC/Transforms/PointsToSolver.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Value.h"

#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <string>
#include <vector>

namespace mlir::wtc {

class ClosedWorld;

class PointsTo {
public:
    // `world` says which symbols the files linked with the module name or
    // define; without it, none.
    // `verdict`: classes (by a part of their name) print() says whether the
    // outside names an object of, for the tests and measurements.
    PointsTo(ModuleOp module, pointsto::Options options = {}, const ClosedWorld *world = nullptr,
             std::vector<std::string> verdict = {});
    ~PointsTo();

    // The node of a value, or pointsto::kNone when the module never uses it.
    pointsto::Node nodeOf(Value v) const;
    pointsto::Solver &solver();
    // What the outside can name, and the location of what it makes.
    pointsto::Node outside() const;
    pointsto::Loc outsideValues() const;

    // Every location of every alloca and global that holds something, and
    // what; what the outside names; the operations not modelled; then the
    // counts. For the tests.
    void print(llvm::raw_ostream &os);

private:
    class Builder;
    std::unique_ptr<Builder> builder;
};

}  // namespace mlir::wtc

#endif
