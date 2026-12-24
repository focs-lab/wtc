#ifndef WTC_TRANSFORMS_POINTSTO_H
#define WTC_TRANSFORMS_POINTSTO_H

// The points-to sets of a CIR module, by the inclusion-based solver of
// PointsToSolver.h. The closed world of lifting (conditions (f) and (a),
// ClosedWorld.h) decides by them, through escapes() below; `wtc-opt
// --wtc-points-to` prints them, for the tests.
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
// reused, [basic.life]). An object made there makes the objects it holds,
// its bases and members, for which no constructor need run.
// Calling a member function on, or reaching a member through, storage that
// holds no object of the class is undefined behaviour ([class.mfct.non.static],
// [basic.lval]). Classes are compared by name, so that the record types a
// joined module keeps apart for one class are one class; a constructor's
// object is not filtered, a union, an empty class and an incomplete one
// never are, and nothing is filtered in C.
//
// A virtual call that may reach a function of a vtable only declared here
// goes to the module's functions only if every vptr it may read holds
// vtables defined here, and, where it holds a declared one too, the
// constructor of every complete object constructed in its object stores
// only vtables defined here (read from its body's address points; one
// that reads a VTT counts as storing a declared one, and one with no body
// here is handed the object, which is then the outside's): then the declared vtable was stored by a base
// subobject's constructor (one handed cir.base_class_addr) and overwritten
// by the derived one's. A complete object of a class whose vtable is only
// declared constructed there (storage reused, [basic.life]; a member of a
// library class), no complete object seen, or anything the outside made,
// leaves the call to the outside. Classes are matched through those
// address points, never by their names.

#include "WTC/Transforms/PointsToSolver.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Value.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mlir::wtc {

class ClosedWorld;

// Condition (f) and the escape part of (a) (ClosedWorld.h, docs/lifting.md
// "A closed world"): whether code the pass does not see may reach an
// object of a candidate, a C++ class or a C struct, by these sets. The
// candidate's own functions (`own`), whose bodies the rewrite replaces,
// are left out: a call of one hands it the object, and the elements go in
// and out by value, or through what an argument that points to an element
// points to. Its constructors and destructors (`objectFns`) are walked, and
// handed the object too. The object escapes when the outside names a
// location of the allocation it may be in, or when it may be a value the
// outside makes; the remark names the root that made it so, and, for a
// collapsed object, what collapsed it. Apart from escaping, the module
// itself may read the object as another type (a cast, a slot read through a
// cast, a union's member, a copied pointer), checked as the contract says.
// Solving stops, and the object escapes, when the outside's set grows to
// "anything" or when the work budget the closed world gives
// (ClosedWorld::workBudget, the lifting passes' option work-budget) is
// spent; the remark says which.
//
// The same solution answers for the destinations of the elements the own
// functions take out. The original wrote one with its mutex held, so the
// program may read it under the queue's order: two threads that pop into
// one variable, or one that reads what another popped once a later
// operation tells it to. The substitute writes it with no lock. A
// destination is the calling thread's own when it is a local, of any
// function, whose address no thread can come by: it is in no global, in
// nothing allocated, in no element, nothing a thread or a callback is
// started with leads to it, and the outside does not name it.
struct EscapeQuery {
    llvm::DenseSet<Operation *> own;
    llvm::DenseSet<Operation *> objectFns;
    // Which argument of a call of an own function is the object.
    std::function<std::optional<unsigned>(cir::FuncOp)> self;
    std::function<bool(llvm::StringRef)> namesSymbol;
    std::function<bool(cir::FuncOp)> namesFunction;
    std::function<bool(llvm::StringRef)> definedElsewhere;
    // A function's name in a remark.
    std::function<std::string(cir::FuncOp)> nameOf;
    // The types a value that may point to the object may be cast to point
    // to: its own, a record that holds it, void, a byte.
    std::function<bool(mlir::Type)> allowedPointee;
    // Which argument of a call of an own function is where it puts the
    // element it takes out, if any.
    std::function<std::optional<unsigned>(cir::FuncOp)> destination;
    // Which argument of one is a ring of the caller's, whose cells hold the
    // elements it moves (a C queue's batches), if any.
    std::function<std::optional<unsigned>(cir::FuncOp)> callersRing;
    // The elements' type, when known: an argument that points to one passes
    // the element through what it points to, any other as itself.
    mlir::Type elementType;
    bool linked = false;
};

struct EscapeResult {
    // Why the object may be reached by code the pass does not see.
    std::optional<std::string> escape;
    // Where the module itself reads it as another type.
    std::optional<std::string> reread;
    // A destination that is not the calling thread's own: what it is, and
    // the call it is handed to.
    std::optional<std::string> sharedDestination;
};

EscapeResult escapes(ModuleOp module, const EscapeQuery &q, const ClosedWorld *world);

// The topology analysis's question (QueueOwnershipAnalysis.cpp,
// poisonEscapes): whether code the module does not show may name an object,
// and so push to a queue on a thread nobody counts. `sites` are the
// operations that make the objects (a global, an alloca, a call of an
// allocator), `handles` values that point to them.
struct ObjectGroup {
    llvm::SmallVector<Operation *, 4> sites;
    llvm::SmallVector<Value, 8> handles;
};

// One solution of the module answers for every group (PointsTo::forTopology,
// named()). It differs from the closed world's in what it takes for granted:
//
//   - the program may be open (ClosedWorld::openWorld): then every symbol
//     with external linkage is named elsewhere;
//   - no filter of member steps and member calls by class: those drop a
//     pointer kept in storage reused by a placement new, which would hide
//     an escape. The rules of virtual calls stay, without which the
//     destructors of all control blocks and threads are one: a vtable is
//     read only by the C++ ABI's reads, a call reaches a function of a class
//     that holds the call's, a slot of a vtable of one, and, here only, on
//     the objects whose vptr may hold a vtable with that function;
//   - the shim's functions are walked as written, each for itself, not as
//     one node any of whose functions hands back what another was handed: a
//     queue's address would come out of every pop;
//   - an operation of the dialect is a call of the function it was lifted
//     from; one written by hand, with none, moves its elements in and out of
//     the queue it is on;
//   - an inline function or class a linked file has a copy of is there what
//     it is here (the one-definition rule), so neither a call of it nor its
//     vtable hands anything over;
//   - the shim's functions hand their own object to nobody (standIns in
//     PointsTo.cpp), nor do the runtime's calls of the system;
//   - text on the standard output, an address among it, names nothing, as
//     long as no file in sight names stdout, freopen or dup2.
//
// An address is followed through values. An integer the program
// converts one to, and then uses as an index, compares or tests, names the
// object, since what it picks spells the address and holds nothing the sets
// follow. A comparison of pointers, and what library code does with an
// address, are taken to tell nobody.
//
// An answer the sets cannot give -- the budget spent, a set grown to
// "anything", an object the solution does not know -- is a reason too.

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
    // The closed world's query (escapes()).
    static EscapeResult closedWorld(ModuleOp module, const EscapeQuery &q, const ClosedWorld *world);
    // The topology analysis's solution, and why the outside may name one of a
    // group's objects, or none.
    // With `wholeProgram`, no other file can operate on a queue, and one is
    // named only if a handle of an operation on it may come from outside.
    static std::unique_ptr<PointsTo> forTopology(ModuleOp module, const ClosedWorld &world, bool wholeProgram);
    std::optional<std::string> named(const ObjectGroup &group);
    // Whether a load from `at` gives nothing but what the `stored` values and
    // the `constants` may point to. What the outside may have put there does
    // not count: it has no address of an object it cannot name (named()).
    bool holdsOnly(Value at, llvm::ArrayRef<Value> stored, llvm::ArrayRef<Attribute> constants);

    // The functions of the module that only its own indirect calls call, and
    // which calls those are: no code outside may name the function, call it
    // back or be handed it, and every call that may reach it is an indirect
    // call here. Empty when the sets are incomplete.
    using CallTargets = llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 2>>;
    CallTargets calledOnlyHere();

    // Every location of every alloca and global that holds something, and
    // what; what the outside names; the operations not modelled; then the
    // counts. For the tests.
    void print(llvm::raw_ostream &os);

private:
    class Builder;
    explicit PointsTo(std::unique_ptr<Builder> solved);
    std::unique_ptr<Builder> builder;
};

}  // namespace mlir::wtc

#endif
