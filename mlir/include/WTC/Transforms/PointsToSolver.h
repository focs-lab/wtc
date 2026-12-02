#ifndef WTC_TRANSFORMS_POINTSTOSOLVER_H
#define WTC_TRANSFORMS_POINTSTOSOLVER_H

// An inclusion-based points-to solver: the constraint system and its
// fixpoint, with no knowledge of CIR (PointsTo.h builds the constraints
// from a module), on which the closed world of lifting decides
// (escapes(), PointsTo.h).
//
// The memory is made of objects, each with its locations: one per field,
// at the byte offsets the client gives when it creates the object, so that
// a constraint on a field is an edge between existing nodes and never
// waits for a location to appear. An object of no known layout has one
// location. A location is found by its offset, rounded down to the field
// that holds the byte, after the client's normalisation (an array's
// elements are one, say). Some arrays keep their elements apart (storage
// of bytes in which objects are built, a vtable's slots); the client names,
// for an offset in one, the bytes a pointer moved along it may reach. An
// object collapses to one location when the client asks, or when a step or
// a copy leaves it: every location's contents become one node.
//
// A node is a set of locations: a value's, or a location's contents.
// Constraints are inclusions between them, in the direction of the flow:
//
//   addressOf(n, l)       n holds l
//   copy(a, b)            b holds what a holds
//   load(p, d)            d holds what every location p holds holds
//   store(p, s)           every location p holds holds what s holds
//   field(p, d, k)        d holds the location k bytes past each one p holds
//   fieldAnywhere(p, d)   d holds each object p holds, collapsed
//   stride(p, d, bytes, reinterpreting)
//                         a pointer moved along an array: where the array
//                         keeps its elements apart, d holds every location
//                         a move may reach; elsewhere a typed pointer stays
//                         at its element (the client adds the copy p -> d),
//                         and a byte pointer may reach any byte of the
//                         object: it collapses the object when the client
//                         says the pointer reinterprets it, and otherwise
//                         holds every location of it
//   loadRange(p, d, n)    d holds what the locations of the n bytes from each
//                         location p holds hold (0: to the object's end)
//   storeRange(p, s, n)   those locations hold what s holds
//   copyBytes(d, s, n)    the n bytes from each location s holds are copied,
//                         byte by byte at the same relative offset, to
//                         each location d holds (0: to the source's end)
//   onLocation(p, f)      f is called once for each location p holds
//
// The fixpoint propagates differences: a node passes on, and applies its
// constraints to, only the locations it gained since it last did. Copy
// edges that close a cycle are found lazily, when an edge's two ends hold
// the same set, and the cycle's nodes are merged into one (a union-find;
// every use of a node goes through its representative).
//
// A set larger than the bound (Options::maxSetSize) is widened to
// "anything": the one location Solver::anything, which stands for every
// location. Nothing is dropped: a node that holds it may point anywhere, a
// load through it may read anything, and a store through it may write into
// every location, which every load then reads. The sets the bound widened
// are counted apart from those that hold "anything" for another reason (a
// result of a function with no body here, say), so that a client can tell
// an answer it may use from one that gave up.

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SparseBitVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mlir::wtc::pointsto {

using Node = unsigned;
using Loc = unsigned;
using Object = unsigned;
using LocSet = llvm::SparseBitVector<>;

constexpr unsigned kNone = ~0u;

struct Options {
    // Sets larger than this are widened to "anything" (0: no bound).
    unsigned maxSetSize = 4096;
    // Depth-first steps one search for a cycle may take.
    unsigned cycleSearchSteps = 20000;
    // The client's type filters (PointsTo.h), on or off.
    bool typeFilters = true;
    // The work solving may do, counted as constraints applied to a
    // location, locations passed along copy edges, and pairs copied and
    // bytes a copy or a range scanned, summed (Stats: applied + propagated
    // + scanned): when it is spent, solving stops and the sets are left
    // incomplete (0: no budget). The count is the same on every run of one
    // module, whatever the host.
    unsigned long workBudget = 0;
};

// How the client lays out an object: which offset a byte offset stands for
// (an array's elements are one, say), and, for an offset in an array whose
// elements are apart, the bytes [begin, end) a pointer moved along it may
// reach. Both may be left empty.
struct Layout {
    std::function<int64_t(int64_t)> normalize;
    std::function<std::pair<uint64_t, uint64_t>(uint64_t)> spread;
};

struct Stats {
    unsigned long nodes = 0, objects = 0, locations = 0, constraints = 0;
    unsigned long merged = 0;        // nodes merged into others by cycle detection
    unsigned long cycleSearches = 0;
    unsigned long widened = 0;       // nodes whose set the bound widened to "anything"
    unsigned long anywhere = 0;      // nodes that hold "anything", widened or not
    unsigned long collapsed = 0;     // objects collapsed to one location
    unsigned long outOfBounds = 0;   // steps and copies that left an object (and collapsed it)
    unsigned long applied = 0;       // constraints applied to a location
    unsigned long propagated = 0;    // locations passed along copy edges
    unsigned long scanned = 0;       // pairs copied, and bytes a copy or a range scanned
};

class Solver {
public:
    explicit Solver(Options o = {});

    // An object with locations at the given byte offsets (offset 0 is
    // always one) within `size` bytes (0: no known extent). The layout's
    // `normalize`, when given, maps a byte offset to the one the object's
    // layout stands it for (an element of an array to the first), or
    // kNoOffset when the offset is outside the object.
    static constexpr int64_t kNoOffset = INT64_MIN;
    Object addObject(llvm::ArrayRef<uint64_t> fieldOffsets, uint64_t size, std::string name, Layout layout = {});
    // An object of one location (a function, storage of no known layout).
    // One that stands for every offset of itself (what the outside makes,
    // say) is collapsed from the start, and not counted as collapsed.
    Object addOpaqueObject(std::string name, bool everyOffset = false);
    // The location that holds the byte at `offset` of the object, or kNone
    // when it is outside the object.
    Loc location(Object o, int64_t offset);
    Loc firstLocation(Object o) { return objects[o].fields.front().second; }
    void collapse(Object o);
    // An object nobody writes into (the C++ ABI's data, a vtable): a store
    // or a copy into it adds nothing to what its locations hold. What the
    // client puts there itself (addressOf on its contents) it holds.
    void readOnly(Object o) { objects[o].readOnly = true; }
    // A table only the C++ ABI's reads read (a vtable group): a load, a
    // range read or a copy of bytes reads nothing from it unless it is one
    // of those (load or loadRange with `abi`).
    void table(Object o) { objects[o].table = true; }
    bool isTable(Object o) const { return objects[o].table; }
    bool isReadOnly(Object o) const { return objects[o].readOnly; }

    Node addNode();
    Node contents(Loc l) { return locations[l].contents; }

    void addressOf(Node n, Loc l);
    void copy(Node from, Node to);
    void load(Node ptr, Node dst, bool abi = false);
    void store(Node ptr, Node src);
    void field(Node ptr, Node dst, int64_t offset);
    void fieldAnywhere(Node ptr, Node dst);
    void stride(Node ptr, Node dst, bool bytes, bool reinterpreting = true);
    // byteStep(p, d, k, r, e): a byte pointer moved by the constant k: d
    // holds, for each location p holds, the location k bytes on from its
    // start when that is a location's start inside the object, or, when the
    // result is only a pointer to an empty class (e), the location that
    // holds that byte; otherwise as stride(p, d, true, r).
    void byteStep(Node ptr, Node dst, int64_t offset, bool reinterpreting, bool toEmpty);
    void loadRange(Node ptr, Node dst, uint64_t length, bool abi = false);
    void storeRange(Node ptr, Node src, uint64_t length);
    void copyBytes(Node dstPtr, Node srcPtr, uint64_t length);
    void onLocation(Node ptr, std::function<void(Loc)> f);
    // filter(p, d, k): d holds each location p holds that the client's
    // predicate passes for kind k (setFilter), asked once per location and
    // kind; allow(k, l) passes l for k from then on, and what was held back
    // at it goes on.
    void setFilter(std::function<bool(unsigned, Loc)> passes) { filterPasses = std::move(passes); }
    void filter(Node ptr, Node dst, unsigned kind);
    void allow(unsigned kind, Loc l);
    // Ask the predicate again for every location held back; whether any
    // passed now.
    bool recheckHeld();
    unsigned long heldCount() const { return held.size(); }

    void solve();
    // Stop solving once n holds "anything": a client whose answer is then
    // decided (the closed world's, PointsTo.h) need not go on. The sets are
    // left incomplete.
    void stopWhenAnything(Node n) { stopNode = n; }
    bool stopped() const { return halted; }
    // For a client's diagnostics: what the stop node held when it was
    // widened, and whether the bound widened it or "anything" came along an
    // edge from `from`.
    struct StopWiden {
        LocSet held;
        bool byBound = false;
        Node from = kNone;
    };
    const StopWiden &stopWidened() const { return stopWiden; }
    // The sizes of what the solver keeps, for a client's diagnostics: the
    // locations the sets hold and have passed on, the copied pairs, the
    // edges searched for cycles, the locations a filter holds back, the
    // edges and constraints.
    std::vector<std::pair<const char *, unsigned long>> sizes() const {
        unsigned long held_ = 0, done_ = 0, edges = 0, consN = 0;
        for (Node n = 0; n < rep.size(); ++n) {
            if (rep[n] != n) continue;
            held_ += pts[n].count();
            done_ += done[n].count();
            edges += succ[n].size();
            consN += cons[n].size();
        }
        return {{"set locations", held_}, {"passed-on locations", done_}, {"edges", edges}, {"constraints on nodes", consN},
                {"cycle checks", cycleChecked.size()},
                {"held back", held.size()}, {"starts", starts.size()}, {"pending", pending.size()}};
    }
    // The first node the bound widened, or kNone.
    Node firstWidened() const { return firstBound; }
    // Whether solving stopped because the work budget was spent.
    bool budgetSpent() const { return spent; }
    unsigned long workDone() const { return counts.applied + counts.propagated + counts.scanned; }

    // The answers, once solved.
    const LocSet &pointsTo(Node n) { return pts[find(n)]; }
    // What a location holds: its contents, and what was stored through
    // "anything", which every location may hold. A client that reads a
    // location's contents itself, not through a load, asks this.
    LocSet holds(Loc l);
    // The node that stands for n (cycles are merged), and each copy edge
    // between such nodes, for a client's diagnostics.
    Node representative(Node n) { return find(n); }
    // A constraint that derives a node's values from a pointer's (a load,
    // a step, a filter) counts as an edge from the pointer.
    void forEachEdge(const std::function<void(Node, Node)> &f) {
        for (Node a = 0; a < succ.size(); ++a)
            if (rep[a] == a)
                for (Node b : succ[a]) f(a, find(b));
        for (const Constraint &c : constraints)
            if (c.other != kNone &&
                (c.kind == Kind::Load || c.kind == Kind::Field || c.kind == Kind::FieldAnywhere ||
                 c.kind == Kind::Stride || c.kind == Kind::ByteStride || c.kind == Kind::ByteWalk ||
                 c.kind == Kind::Filter || c.kind == Kind::LoadRange))
                f(find(c.ptr), find(c.other));
    }
    bool anywhere(Node n) { return pts[find(n)].test(anything); }
    Object objectOf(Loc l) const { return locations[l].object; }
    uint64_t offsetOf(Loc l) const { return locations[l].offset; }
    const std::string &nameOf(Object o) const { return objects[o].name; }
    bool isCollapsed(Object o) const { return objects[o].collapsed; }
    // What collapsed an object, for diagnostics.
    const char *collapsedBy(Object o) const { return objects[o].why ? objects[o].why : ""; }
    unsigned collapseSite(Object o) const { return objects[o].whySite; }
    // The client's site of the constraints added from now on.
    void setSite(unsigned s) { site = s; }
    llvm::ArrayRef<std::pair<uint64_t, Loc>> fieldsOf(Object o) const { return objects[o].fields; }
    unsigned numObjects() const { return objects.size(); }
    Stats stats() const;
    const Options &settings() const { return options; }

    // The one location that stands for every location.
    Loc anything = kNone;

private:
    struct ObjectData {
        std::string name;
        uint64_t size = 0;
        bool collapsed = false;
        bool readOnly = false;  // nobody writes into it (readOnly)
        bool table = false;     // read only by the C++ ABI's reads (table)
        const char *why = nullptr;  // what collapsed it
        unsigned whySite = kNone;   // the site of the constraint that did
        std::vector<std::pair<uint64_t, Loc>> fields;  // by offset, ascending
        Layout layout;
    };
    struct LocationData {
        Object object;
        uint64_t offset;
        Node contents;
    };
    enum class Kind : uint8_t {
        Load, Store, Field, FieldAnywhere, Stride, ByteStride, ByteWalk, LoadRange, StoreRange, CopyDst, CopySrc,
        Callback, Filter, ByteStep
    };
    struct Constraint {
        Kind kind;
        Node ptr, other;  // the node whose locations trigger it, and the other end
        int64_t offset = 0;
        uint64_t length = 0;
        unsigned callback = kNone;
        unsigned site = kNone;  // the client's, for diagnostics
        bool abi = false;       // a read of the C++ ABI's, which reads tables too
        bool reinterpreting = false;  // a byte step's pointer, made from a pointer to another type
        bool toEmpty = false;         // a byte step's result, only a pointer to an empty class
    };

    Options options;
    Stats counts;
    std::vector<ObjectData> objects;
    std::vector<LocationData> locations;
    std::vector<LocSet> pts, done;  // a node's set, and what of it it has passed on
    std::vector<llvm::SmallVector<Node, 2>> succ;
    std::vector<llvm::DenseSet<Node>> succSet;
    std::vector<llvm::SmallVector<unsigned, 1>> cons;
    std::vector<Node> rep;
    std::vector<bool> queued;
    std::vector<Node> work;
    std::vector<Constraint> constraints;
    std::vector<std::function<void(Loc)>> callbacks;
    std::function<bool(unsigned, Loc)> filterPasses;
    std::vector<LocSet> filterKnown, filterPass;  // by kind: asked, and passed
    llvm::DenseMap<std::pair<unsigned, Loc>, llvm::SmallVector<Node, 2>> held;
    bool passes(unsigned kind, Loc l);
    llvm::DenseSet<std::pair<Node, Node>> cycleChecked;
    std::vector<Node> loads;  // every load's destination, for what is stored anywhere
    Node writtenAnywhere = kNone;  // what is stored through "anything"
    bool storedAnywhere = false;
    Node stopNode = kNone;
    bool halted = false, spent = false;
    // What a merge left to pass on: locations one side had passed on, to
    // the other side's constraints and successors (merge).
    struct Pending {
        std::vector<unsigned> cons;
        std::vector<Node> succs;
        LocSet locs;
    };
    std::vector<Pending> pending;
    void drainPending();
    StopWiden stopWiden;
    Node firstBound = kNone;
    Node widening = kNone;  // the node whose "anything" an edge passes on
    // The solving loop of solve().
    void solveSets();
    // Whether the work budget is spent, and if so, solving stops.
    bool overBudget() {
        if (options.workBudget && workDone() > options.workBudget) halted = spent = true;
        return spent;
    }
    const char *reason = "the client";  // what a collapse now is for
    unsigned site = kNone, applying = kNone;

    Node find(Node n);
    void push(Node n);
    void add(Node n, Loc l);
    void edge(Node a, Node b);
    void addConstraint(Node n, Constraint c, bool applyNow = true);
    void apply(const Constraint &c, Loc l);
    void widen(Node n, bool byBound = false);
    void merge(Node keep, Node gone);
    void detectCycle(Node n, Node s);
    // The fields of `o` whose offsets lie in [from, to).
    llvm::SmallVector<Loc, 8> fieldsIn(Object o, uint64_t from, uint64_t to);
    // The locations of the `length` bytes from `l` (0: to the object's end).
    llvm::SmallVector<Loc, 8> bytesFrom(Loc l, uint64_t length);
    // The offsets at which the bytes `l` stands for begin (empty: unknown).
    llvm::SmallVector<uint64_t, 4> startsOf(Loc l);
    static constexpr uint64_t kScanBytes = 65536;
    llvm::DenseMap<Loc, llvm::SmallVector<uint64_t, 4>> starts;
    void copyPair(Loc dst, Loc src, uint64_t length);
    void stepOut(Object o);
};

}  // namespace mlir::wtc::pointsto

#endif
