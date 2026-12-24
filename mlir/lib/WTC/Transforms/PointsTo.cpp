#include "WTC/Transforms/PointsTo.h"
#include "WTC/AssemblyNames.h"
#include "WTC/Transforms/ClosedWorld.h"
#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/LiftNames.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Path.h"

#include <array>
#include <map>

using namespace mlir;
using namespace mlir::wtc;
using namespace mlir::wtc::pointsto;

class PointsTo::Builder {
    friend class PointsTo;

public:
    Builder(ModuleOp module, Options o, const ClosedWorld *world) : module(module), dl(module), s(o), world(world) {}

    void build();
    Node nodeOf(Value v) const {
        auto it = values.find(v);
        return it == values.end() ? kNone : it->second;
    }
    void print(llvm::raw_ostream &os);
    // For each class whose name contains one of these, whether the outside
    // names an object that holds one (`--wtc-points-to=verdict=...`).
    std::vector<std::string> verdictClasses;
    std::vector<Operation *> sites;  // the operation each constraint came from, by its site
    void printVerdict(llvm::raw_ostream &os, const std::string &cls);
    void explain(llvm::raw_ostream &os);

    ModuleOp module;
    DataLayout dl;
    Solver s;
    const ClosedWorld *world;

    // What the outside can name, and the location of what it makes.
    Node outside = kNone;
    Loc made = kNone;

private:
    llvm::DenseMap<Value, Node> values;
    llvm::DenseMap<Operation *, Node> rets, varargs;
    llvm::DenseMap<Operation *, Object> allocas, heaps, functions;
    llvm::DenseMap<Object, Operation *> functionOf;
    llvm::StringMap<Object> globals;
    std::optional<std::string> assembly;  // the module's, once asked
    std::vector<Object> printed;  // the allocas' and globals' objects, in the module's order
    llvm::DenseSet<std::pair<Operation *, Operation *>> linked;  // indirect call, function
    llvm::DenseMap<Operation *, unsigned> heapsIn;               // a function's heap sites so far
    // mlir::DataLayout checks the module's layout again at every query.
    llvm::DenseMap<Type, uint64_t> sizes;
    llvm::DenseMap<std::pair<Type, unsigned>, uint64_t> memberOffsets;
    // The addresses the module converts to integers anywhere (exposed, in
    // the sense of C's provenance model), and how many conversions back
    // there are.
    Node exposed = kNone;
    unsigned long intToPtr = 0;
    // The objects whose address the module converts to an integer.
    unsigned long exposedObjects() {
        if (exposed == kNone) return 0;
        llvm::DenseSet<Object> objects;
        for (Loc l : s.pointsTo(exposed)) objects.insert(s.objectOf(l));
        return objects.size();
    }
    Node exposedNode() {
        if (exposed == kNone) exposed = s.addNode();
        return exposed;
    }

    Node node(Value v) {
        auto [it, fresh] = values.try_emplace(v, 0);
        if (fresh) it->second = s.addNode();
        return it->second;
    }
    Node ret(Operation *f) {
        auto [it, fresh] = rets.try_emplace(f, 0);
        if (fresh) it->second = s.addNode();
        return it->second;
    }
    Node vararg(Operation *f) {
        auto [it, fresh] = varargs.try_emplace(f, 0);
        if (fresh) it->second = s.addNode();
        return it->second;
    }

    uint64_t sizeOf(Type t);
    uint64_t memberOffset(cir::RecordType r, unsigned i);
    // Whether an array keeps its elements apart: storage of bytes, in which
    // the program may build objects whose members must stay apart, cut into
    // cells of a pointer's size (up to kSpreadBytes; a larger one is one
    // location), and a vtable's slots.
    static constexpr uint64_t kSpreadBytes = 4096, kCell = 8;
    // Smaller for the topology analysis: a closure's or an optional's buffer
    // stays apart, while the storage of an object that holds a queue by
    // value (make_shared<pool>()) is one location, not hundreds.
    uint64_t spreadBytes() const { return topologyQuery ? 256 : kSpreadBytes; }
    bool spread(cir::ArrayType a, bool vtable);
    // The fields of a type: its scalars, an array's first element only
    // unless the array keeps its elements apart.
    void fieldsOf(Type t, uint64_t base, bool vtable, std::vector<uint64_t> &out, unsigned depth = 0);
    // The offset a byte offset of a type stands for (an array's elements
    // are its first, unless they are apart); Solver::kNoOffset outside it.
    int64_t normalize(Type t, int64_t off, bool vtable);
    // For an offset in an array whose elements are apart, the bytes a
    // pointer moved along it may reach: the array, or, when it begins where
    // an enclosing subobject does, the largest such subobject (a byte
    // pointer formed from that subobject reaches all of it); {0, 0}
    // elsewhere.
    std::pair<uint64_t, uint64_t> spreadAt(Type t, uint64_t off, bool vtable);
    Layout layoutOf(Type t, bool vtable);
    Object typedObject(Type t, std::string name, bool vtable = false);
    // A heap object of type t at every element: an array of t of no known
    // extent.
    Object heapObject(Type t, std::string name);
    // A record value's temporary: a record value is the address of one,
    // written where the value is made, so that its members stay apart and
    // copies of the value alias it.
    llvm::DenseMap<Operation *, Object> temporaries;
    Node temporary(Operation *op, Type t);

    Object globalObject(StringRef sym);
    Object functionObject(cir::FuncOp f);
    Loc symbolLocation(StringRef sym, ArrayAttr indices);
    // The addresses a constant holds, at their offsets in it.
    void flatten(Attribute a, Type t, uint64_t base, const std::function<void(uint64_t, Loc)> &at);

    void global(cir::GlobalOp g);
    void visit(Operation *op, cir::FuncOp f);
    // A scalar moved to or from memory. One wider than a pointer (a 128-bit
    // integer, a vector) may be several pointers at once: an atomic pair, a
    // structure copied by the word.
    void loadScalar(Node ptr, Value v, bool abi = false) {
        const uint64_t size = sizeOf(v.getType());
        if (size > kCell) s.loadRange(ptr, node(v), size, abi);
        else s.load(ptr, node(v), abi);
    }
    void storeScalar(Node ptr, Value v) {
        const uint64_t size = sizeOf(v.getType());
        if (size > kCell) s.storeRange(ptr, node(v), size);
        else s.store(ptr, node(v));
    }
    // Whether a byte pointer was made, in this function, from a pointer to
    // another type than a byte or void: by a cast, through the steps and
    // the local slots it went through since.
    // Whether a byte pointer was made in this function from a pointer to
    // another type. `slots` are the local slots being followed: a slot
    // reached again from its own stores (p = p - 1) adds nothing to what
    // its other stores make it.
    bool reinterprets(Value v, unsigned depth = 0);
    bool reinterprets(Value v, unsigned depth, llvm::SmallPtrSetImpl<Operation *> &slots);
    // Whether the address of a slot, `ref`, is only loaded from and stored
    // into, with nothing reinterpreted, by the function it is handed to.
    bool onlyLoadedStored(Value ref, unsigned depth, llvm::SmallPtrSetImpl<Operation *> &slots);
    void call(cir::CIRCallOpInterface c, cir::FuncOp f);
    void link(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results);

    std::string locationName(Loc l);

    // ---- the outside ----
    Object madeObject = kNone, abiObject = kNone, runtimeObject = kNone;
    // A function of a vtable or other C++ ABI data only declared here: the
    // library's, apart from what the outside makes, so that a virtual call
    // that may reach a function of the module too goes there.
    Loc abi = kNone;
    // Storage the lifted runtime allocates.
    Loc runtimeStorage = kNone;
    Node madeNode = kNone, runtimeNode = kNone, threadsNode = kNone;
    llvm::DenseSet<Object> readOnly;
    // Whether a class is empty: no member but padding, or members that
    // hold no data. ClangIR gives an empty class one byte of padding, and
    // leaves an empty base out of a derived class's record.
    static bool emptyClass(cir::RecordType c);
    // A union whose members are only arrays of bytes and empty classes
    // (std::aligned_storage's type): its largest array, which its layout
    // is; otherwise t itself.
    Type bytesOfUnion(Type t);
    // The constants defined here: no object is created in one but those
    // its type declares (docs/lifting.md, "A constant holds only the
    // objects its type declares").
    llvm::DenseSet<Object> constants;
    // The type_info objects defined here (_ZTI): objects of classes derived
    // from std::type_info, which ClangIR gives no record of the class.
    llvm::DenseSet<Object> typeInfos;
    llvm::DenseSet<Operation *> exposedFunctions, unknownSites;
    llvm::DenseMap<Object, Type> types;  // a typed object's type (a heap object's element)
    RuntimeFiles runtimeFiles;
    // An indirect call whose callee may be a function of the ABI's data;
    // for a virtual call, the address of the vptr it reads.
    struct AbiCall {
        Operation *site;
        Node vptr;
        llvm::SmallVector<Node, 4> args, results;
        bool done = false;
    };
    llvm::DenseSet<Object> moduleVtables;  // the vtables defined here
    // The vtable groups defined here that hold each function's address, by
    // their symbols.
    llvm::DenseMap<Operation *, llvm::SmallVector<StringRef, 2>> vtablesOf;
    // Whether a class, named as a vtable group's demangled name gives it, is
    // one only the program's own files have code for: a closure type, a
    // class of an anonymous namespace, a class local to a function, or a
    // template instantiated on one of these.
    static bool moduleOnlyClass(StringRef name);
    static bool closureNumber(StringRef mangled);
    // The filter kinds of the object of a virtual function the outside
    // calls, by the function's class: objects of it the outside holds, and
    // what the outside makes only if `made`.
    llvm::DenseMap<unsigned, std::pair<cir::RecordType, bool>> outsideThisKinds;
    llvm::DenseSet<Object> declaredTables;            // the vtables only declared here
    // The address points of each vtable group defined here, by byte
    // offset: where a cir.vtable.address_point or a VTT's entry points.
    llvm::DenseMap<Object, llvm::SmallVector<uint64_t, 4>> addressPoints;
    void addAddressPoint(llvm::StringRef sym, int64_t off);
    // Byte offset of an address point (a vtable's index in its group, and
    // the slot within it) in the group's record.
    int64_t addressPointOffset(llvm::StringRef sym, int64_t index, int64_t slot);
    // The filter kinds of virtual calls' vptrs: the call's static class
    // and its slot.
    llvm::DenseMap<unsigned, std::pair<cir::RecordType, uint64_t>> vptrKinds;
    // Whether a vptr location may be one an object of a class derived from
    // `c` holds, read at slot `slot`.
    bool vptrMay(Loc l, cir::RecordType c, uint64_t slot);
    // The class a vtable group is for: the object's class of every
    // constructor or destructor that stores one of its address points, when
    // they are one record; none otherwise (the group is then not filtered).
    cir::RecordType vtableClass(Object o);
    llvm::DenseMap<Object, llvm::SmallVector<cir::RecordType, 2>> vtableStorers;
    // The constructors of the complete objects constructed in each object:
    // a constructor called on an object that is no base subobject of
    // another's being constructed.
    llvm::DenseMap<Object, llvm::SmallVector<Operation *, 2>> completeAt;
    // Whether a constructor stores, into the object it builds, a vtable only
    // declared here (its own class's, read from its body's address points).
    llvm::DenseMap<Operation *, bool> storesDeclaredTable;
    bool storesDeclared(cir::FuncOp ctor);
    std::vector<AbiCall> abiCalls;
    llvm::DenseSet<Operation *> abiCallSites;
    std::map<std::string, unsigned> unmodelled;  // operations not modelled that take or make an address
    unsigned long unknownCalls = 0;
    unsigned long unmodelledCount() const {
        unsigned long n = 0;
        for (auto &[name, k] : unmodelled) n += k;
        return n;
    }
    bool outsideAnything = false;  // the outside may name "anything"
    bool virtualMethods = false;   // a pointer to a virtual member function is made

    // ---- the type filters (C++ only) ----
    bool cxx = false;
    // Which argument is a member function's object (its `this`), or none.
    llvm::DenseMap<Operation *, std::optional<unsigned>> thisArgs;
    std::optional<unsigned> thisArg(cir::FuncOp g);
    // The class a filter passes, by name: one class may be several record
    // types in a module that wtc-link joined. The name is the front end's,
    // less the suffixes added to it: the layout of a base subobject whose
    // tail padding a derived class reuses is the record "<class>.base", and
    // wtc-link renames a unit's own record "<name>.u<N>" (a class of an
    // anonymous namespace, or one another unit defines otherwise), the
    // class and its ".base" record each on its own grounds. Both suffixes
    // are stripped, in any order and as often as they occur; that can only
    // make more records one class, so the filter passes more.
    static std::string classKey(cir::RecordType r) {
        StringRef n = recordName(r);
        for (bool more = true; more;) {
            more = n.consume_back(".base");
            size_t dot = n.rfind(".u");
            if (dot != StringRef::npos && dot + 2 < n.size() && llvm::all_of(n.drop_front(dot + 2), llvm::isDigit)) {
                n = n.take_front(dot);
                more = true;
            }
        }
        return squashSpaces(n);
    }
    // Whether a record is the class: the same type, or one of the same name.
    static bool sameClass(Type t, cir::RecordType c) {
        auto r = dyn_cast_or_null<cir::RecordType>(t);
        return r && (r == c || (r.getName() && c.getName() && classKey(r) == classKey(c)));
    }
    // Whether an object of class `c` may begin at offset `off` of type `t`:
    // a subobject there, along those that begin there; enough bytes of an
    // array of bytes, unless `storage` is false (the bytes of a constant,
    // in which no object is created); any member of a union; nothing known
    // (incomplete, padding).
    bool fits(Type t, uint64_t off, cir::RecordType c, bool storage = true, unsigned depth = 0);
    // Whether a type may hold an object of `c` anywhere (in an array of
    // bytes only if `storage`).
    bool mayContain(Type t, cir::RecordType c, bool storage = true, unsigned depth = 0);
    // Whether location `l` may be where an object of `c` begins: by the
    // layout of its object, or because a constructor of `c` ran there.
    bool mayBe(Loc l, cir::RecordType c, bool bytes = true);
    // Whether a class is filtered at all: not a union, not empty (an empty
    // base may share its address with anything), complete.
    bool filtered(cir::RecordType c) const {
        return s.settings().typeFilters && c && !c.isIncomplete() && !c.isUnion() && c.getNumElements() > 0 &&
               !emptyClass(c);
    }
    // A class by its name, as a number; the record types of each.
    llvm::DenseMap<Type, unsigned> classIds;
    llvm::StringMap<unsigned> classByName;
    unsigned nextClass = 0;
    unsigned classOf(cir::RecordType c);
    llvm::DenseSet<std::pair<unsigned, Loc>> constructed;  // where an object of a class may have been made
    // What a location's layout says, once asked, by class, object and
    // offset (a collapsed object is asked again).
    llvm::DenseMap<std::pair<unsigned, Loc>, bool> layoutSays;
    llvm::DenseMap<unsigned, cir::RecordType> classRecord;
    // Whether v is the object of member function f, of class `c`: a load
    // of its `this` slot.
    bool ownObject(Value v, cir::FuncOp f, cir::RecordType c) {
        auto ld = v.getDefiningOp<cir::LoadOp>();
        auto slot = ld ? ld.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
        if (!slot || slot.getName() != "this" || !f || !thisArg(f)) return false;
        auto pt = dyn_cast<cir::PointerType>(f.getBody().front().getArgument(*thisArg(f)).getType());
        return pt && sameClass(pt.getPointee(), c);
    }
    // dst holds what src holds that may be an object of `c`.
    void filter(Node src, Node dst, cir::RecordType c);
    // `t` a record, or an array of them.
    void constructs(Node self, Type t, bool conversion = false);
    // The objects of classes an object of class c holds, itself first: its
    // bases and members, at any depth, every element of an array, by class
    // and offset. An object made in storage of another type makes them all,
    // where no constructor of theirs need run. Empty: more than kParts.
    static constexpr unsigned kParts = 4096;
    const std::vector<std::pair<unsigned, uint64_t>> &partsOf(Type t);
    bool addParts(Type t, uint64_t base, std::vector<std::pair<unsigned, uint64_t>> &out, unsigned depth);
    // By type, not by class: two files may each have a class of one name in
    // an anonymous namespace.
    llvm::DenseMap<Type, std::vector<std::pair<unsigned, uint64_t>>> parts;
    // By class and object: a collapsed object holds them all at one place.
    llvm::DenseSet<std::pair<unsigned, Object>> constructedIn;
    llvm::DenseSet<Object> anyClass;  // an object of too many parts was made in it
    // Whether two types are one, records by name (as the filters compare
    // classes).
    static bool sameType(Type a, Type b, unsigned depth = 0);
    // Whether an indirect call that is not a virtual call may reach `fn`:
    // its parameters' types are the function pointer's.
    bool pointerMayCall(Operation *op, cir::FuncOp fn);
    static bool virtualCall(Operation *op);
    // Whether a load is one of the C++ ABI's reads of a vtable.
    static bool abiRead(cir::LoadOp ld);
    // Whether a virtual call may reach `fn`: its class is the call's static
    // class or derives from it.
    bool virtualMayCall(Operation *op, cir::FuncOp fn);
    // Pass what the filters held back that may now be of their class; whether
    // any was.
    bool releaseHeld();
    // For each distance between two pointers, the objects only one of them
    // may be in: the distance holds their addresses. Whether any was added.
    bool addDistances();
    std::vector<std::array<Node, 3>> distances;
    llvm::DenseSet<std::pair<Node, Loc>> distanceHolds;

    Node madeValues();
    Node runtime();
    Node threads();
    bool definedElsewhere(StringRef sym) const { return world && world->defines(sym); }
    // Whether a function with no body here may be another file's of the
    // program: one a linked file defines, or, when nobody knows the files
    // (wtc-cc -c), one that is not certainly the library's, nor declared by
    // the runtime, which declares syscall itself.
    bool programs(cir::FuncOp g) {
        return definedElsewhere(g.getSymName()) ||
               (topologyQuery && world && world->openWorld() && !certainlyLibrary(g) && !runtimeFiles.contains(g));
    }
    bool isRuntime(cir::FuncOp g) {
        return !topologyQuery && !definedElsewhere(g.getSymName()) && runtimeFiles.contains(g);
    }
    // The outside can name the object (all of it: a pointer to its first
    // byte reaches every byte).
    void root(Object o, const std::string &why) {
        rootGlobals.try_emplace(o, why);
        s.addressOf(outside, s.firstLocation(o));
    }
    void expose(Loc l);
    // What the outside reads of an object it was handed as raw memory (a
    // byte pointer, with a size, through a model that copies memory): all
    // of it, as expose() does for one it was handed through a pointer to a
    // class it can name, unless the object's class is the program's alone.
    void exposeAll(Loc l);
    Node outsideBytes = kNone;
    // A class only the program's files have code for (#91's test, by its
    // record name): an anonymous namespace's, or, in a module that is the
    // whole program, a closure type's ("(lambda at ...)", "f::$_0"), an
    // unnamed class's or a local class's, at any depth of template
    // arguments.
    bool programOnlyClass(cir::RecordType c);
    // The byte ranges of an object of such a class the outside may read and
    // write: its base subobjects, at any depth, of classes it can name; none
    // when the object's class is not the program's alone (all of it, then).
    const llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2> *outsideRanges(Object o);
    void basesWithin(cir::RecordType c, uint64_t off, llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2> &out,
                     unsigned depth);
    std::map<std::string, llvm::SmallVector<std::pair<cir::RecordType, uint64_t>, 2>> basesOf;
    bool basesKnown = false;
    llvm::DenseMap<Object, std::optional<llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2>>> rangesOf;
    // The class of the pointer a cell at an offset holds, when it is one
    // (the outside, reading it, takes it for that class); none for raw
    // memory.
    cir::RecordType typedPointerAt(Type t, uint64_t off);
    // A pointer the outside is handed as one to class `c`: it reads and
    // writes that class's extent at the location it points to, whatever the
    // module's base conversions show of the object's class.
    void handAs(Node from, cir::RecordType c);
    llvm::DenseMap<Type, Node> handedAs;
    void grantExtent(Loc l, cir::RecordType c);
    // Let the outside read and write the bytes [begin, end) of a
    // program-only object, and reach the allocation from them as from a
    // base.
    void grantRange(Object o, uint64_t begin, uint64_t end);
    // The outermost subobject of a class the outside can name (a member or a
    // base, at any depth) that holds the byte at `off` of type `t`; none when
    // the byte is the program-only classes' own.
    std::optional<std::pair<uint64_t, uint64_t>> nameableAround(Type t, uint64_t off);
    // `named`: why the outside may call it; empty, because its address
    // reaches the outside.
    void exposeFunction(cir::FuncOp g, const std::string &named = "");

    PointsTo::CallTargets calledOnlyHere();
    // A call of code the pass does not see.
    void unknown(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results, const std::string &at,
                 const std::string &target, Operation *site = nullptr);

    // ---- causes, for the closed world's remarks ----
    // A function's name in a remark, and where an operation is.
    std::string where(cir::FuncOp f) {
        if (!f) return "a global's initialiser";
        return query && query->nameOf ? query->nameOf(f) : pretty(f.getSymName());
    }
    // A node whose values the outside names, for one reason: the cause a
    // remark gives when the object is among them.
    llvm::StringMap<Node> rootNodes;
    std::vector<std::pair<Node, std::string>> roots;
    Operation *visiting = nullptr;  // the operation whose constraints are being made, for remarks
    std::string at() { return visiting ? " (" + where(visiting) + ")" : std::string(); }
    llvm::StringMap<cir::FuncOp> exposureWhy;  // a remark's text for a function whose address reaches the outside
    // What the outside is handed, for one reason; as raw memory unless
    // `typed` (a pointer to a class it can name, with no size).
    Node handed(const std::string &reason, bool typed = false) {
        const std::string why = reason + at() + (typed ? std::string() : std::string("\x01"));
        auto [it, fresh] = rootNodes.try_emplace(why, 0);
        if (fresh) {
            it->second = s.addNode();
            s.copy(it->second, typed ? outside : outsideBytes);
            roots.push_back({it->second, reason + at()});
        }
        return it->second;
    }
    // A node of the outside's values, for one reason: what a remark says of
    // an object that may be one of them, found by the edges back from what
    // the operations are handed (answer()).
    llvm::StringMap<Node> takenNodes;
    std::vector<std::pair<Node, std::string>> takenWhy;
    Node taken(const std::string &why);
    bool isMade(Loc l) const { return l == made; }
    llvm::DenseMap<Object, std::string> rootGlobals;  // the globals the outside names, and why

    // ---- the query of the topology analysis (forTopology(), PointsTo.h) ----
    bool topologyQuery = false;
    bool wholeProgram = false;
    // Whether another file may name a symbol of external linkage. In an open
    // world any may; an inline function or a template instance is then each
    // file's own copy, and what it hands out is a global with a symbol of
    // its own, which is named by itself.
    bool symbolElsewhere(StringRef sym, cir::GlobalLinkageKind linkage, bool function) const {
        if (!world || cir::isLocalLinkage(linkage)) return false;
        // The compiler's own lists, read above (llvm.compiler.used).
        if (topologyQuery && sym.starts_with("llvm.")) return false;
        if (topologyQuery && function && (cir::isLinkOnceLinkage(linkage) || sym == "main")) return false;
        // So is an inline class's vtable, or its type's description: the other
        // file finds in its copy the same functions, for objects of its own.
        const bool classData = sym.starts_with("_ZTV") || sym.starts_with("_ZTI") || sym.starts_with("_ZTS") ||
                               sym.starts_with("_ZTT") || sym.starts_with("_ZTC");
        if (topologyQuery && classData && cir::isLinkOnceLinkage(linkage)) return false;
        return (topologyQuery && world->openWorld()) || world->names(sym);
    }
    // Whether the link may bind a call of g, whose body is here, to a body
    // that does something else.
    bool replacedElsewhere(cir::FuncOp g) const {
        const auto l = g.getLinkage();
        if (topologyQuery && world && world->openWorld() && cir::isInterposableLinkage(l)) return true;
        const bool oneDefinition = l == cir::GlobalLinkageKind::LinkOnceODRLinkage || cir::isWeakODRLinkage(l);
        if (topologyQuery && oneDefinition) return false;
        return definedElsewhere(g.getSymName());
    }
    // What is printed is the outside's, except, for the topology analysis, in
    // the runtime's own messages, and on the standard output unless a file in
    // sight can point it elsewhere: no file of the program reads it back.
    Node printedTo(cir::FuncOp f, const std::string &name) {
        const bool toStdout = name == "printf" || name == "vprintf" || name == "puts";
        if (topologyQuery && ((toStdout && !stdoutMoved()) || (f && runtimeFiles.contains(f)))) return s.addNode();
        return handed(where(f) + " prints a value that may point to it with " + name);
    }
    bool stdoutMoved();
    std::optional<bool> stdoutMoves;
    // An integer the program's code decides by: an index, a comparison, a
    // truth value. What it picks -- a digit out of a table, a bit set or not
    // -- spells the address the integer was made from, and no value the sets
    // follow carries it, so deciding by one names the object. Of the objects
    // the integer's set holds, only those whose address the program's own
    // code converts to an integer: a set holds others that were merely kept
    // in the same memory. Not in library code, whose hash tables pick a
    // bucket and tell nobody.
    void decidesBy(Value v, cir::FuncOp f) {
        Type t = v.getType();
        if (auto lanes = dyn_cast<cir::VectorType>(t)) t = lanes.getElementType();
        if (topologyQuery && isa<cir::IntType>(t) && programCode(f)) decisions.push_back({v, visiting});
    }
    // How many low bits of an integer its value is made of alone: what an
    // alignment check keeps of an address (`p % 64`, `p & 63`); 64 for any
    // other.
    static unsigned lowBits(Value v);
    // The bits an object's alignment fixes to zero: they tell nothing.
    unsigned alignedBits(Object o);
    llvm::DenseMap<Object, unsigned> alignments;
    bool programCode(cir::FuncOp f) {
        return visiting && !systemCode(visiting->getLoc()) && !(f && runtimeFiles.contains(f));
    }
    std::vector<std::pair<Value, Operation *>> decisions;
    Node programExposed = kNone;
    llvm::DenseSet<std::pair<Node, Loc>> decided;
    // Name what the decisions tell. Whether anything was added.
    bool addDecisions();
    // An operation of the dialect.
    void dialectOp(Operation *op, cir::FuncOp f);
    // What a function of the runtime is handed as the object it is a member
    // of: a stand-in of its class, one for all the class's objects, that
    // every such object holds. Whatever reaches the object reaches what the
    // runtime keeps in it, elements included; the object's own address,
    // which the runtime hands to nobody (its memory of `this` is a futex
    // word, a diagnostic, a guard on a borrowed element), does not mix with
    // the elements in the runtime's memory.
    void standIns(cir::FuncOp g, llvm::SmallVectorImpl<Node> &args);
    llvm::DenseMap<Type, Node> standInOf;
    llvm::DenseSet<Object> standInObjects;
    // A virtual call's arguments as it hands them to `fn`: of the objects it
    // may be on, those whose vptr may hold a vtable with `fn` in it. Asked
    // again as the sets grow (releaseHeld), so that it drops no object the
    // call could reach `fn` on; without it every destructor of one class
    // called through a base takes the objects of all of them.
    llvm::SmallVector<Node, 4> receivers(Operation *op, cir::FuncOp fn, llvm::ArrayRef<Node> args);
    Node receiversOf(cir::FuncOp fn, Node objects);
    llvm::DenseMap<unsigned, llvm::DenseSet<Object>> receiverKinds;  // by filter kind, the vtables
    // A record of the shim's or the runtime's: one location, in the topology
    // analysis. What a queue holds is asked for, not where in it.
    bool runtimeType(Type t) const {
        auto r = topologyQuery ? dyn_cast_or_null<cir::RecordType>(t) : cir::RecordType();
        return r && r.getName() && r.getName().getValue().starts_with("wtc::");
    }
    // An operation on a queue whose code is not here: elements go from its
    // operands into the queue and back.
    void queueOperation(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results);
    std::optional<std::string> namedReason(const ObjectGroup &group);
    bool holdsOnly(Value at, llvm::ArrayRef<Value> stored, llvm::ArrayRef<Attribute> constants);
    // A reason in the program's own code, before one in a library's or the
    // runtime's, whose code an object reaches once it is out.
    std::optional<std::string> programCause(Object o);

    // ---- the query of the closed world (escapes(), PointsTo.h) ----
    const EscapeQuery *query = nullptr;
    // Stop once the outside may name anything: (f) is decided then.
    bool stopEarly = false;
    std::vector<Node> objectNodes;  // what the own functions and constructors are handed as the object
    Node elementsNode = kNone;      // the elements going in and out of the own functions
    // Where the own functions put the elements they take out, by call, and
    // what threads and callbacks are started with (sharedDestination).
    struct Destination {
        Node node;
        Operation *call;
        unsigned arg;
        bool cells;  // what the caller's ring points to, which a batch fills
    };
    std::vector<Destination> destinations;
    std::vector<Node> startedWith;
    std::optional<std::string> sharedDestination();
    // The same read from the code, for one call, where the sets are too
    // coarse: they take every string for a pointer to every other one's
    // buffer, a string's constructor being one function for all of them.
    // `whole`: what the pop writes is the object itself, not a part of it.
    bool ownUntilHere(Operation *call, unsigned arg, bool whole = true, unsigned depth = 0);
    // The operations of the function that hand `address`, or a pointer made
    // from it, on: to memory other than the object itself, to code not seen;
    // `seen` is every such pointer.
    // Whether one of them is returned.
    bool handsOn(Value address, bool whole, bool inside, llvm::SetVector<Operation *> &at, llvm::DenseSet<Value> &seen);
    // Whether a function hands on what it is given as argument `arg`, and
    // whether it may return it, or a pointer made from it; asked again
    // while it is being answered (a recursion), both.
    struct Kept {
        bool kept = true, returned = true;
    };
    Kept keeps(cir::FuncOp g, unsigned arg, bool whole);
    // A member function of one of the library's classes that hold values,
    // which hands on neither its object's address nor an argument's.
    bool holdsValues(cir::FuncOp g, unsigned arg);
    std::map<std::tuple<Operation *, unsigned, bool>, Kept> keepsArg;
    std::vector<std::pair<cir::CastOp, cir::FuncOp>> casts;
    std::vector<std::pair<cir::GetMemberOp, cir::FuncOp>> unionSteps;
    std::vector<std::tuple<Value, Value, cir::FuncOp, Operation *>> copies;  // memcpy's destination and source
    bool own(Operation *g) const { return query && query->own.contains(g); }
    std::optional<std::string> cause(Loc l, unsigned depth = 0);
    std::string where(Operation *op);
    EscapeResult answer();
    std::optional<std::string> reread();
    bool wholeBytes(Value v, unsigned depth);
    void callFunction(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results, Operation *site,
                      cir::FuncOp f);
    void callSymbol(StringRef sym, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results, Operation *site,
                    cir::FuncOp f);
    void runtimeCall(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results);
    void library(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results, Operation *site,
                 cir::FuncOp f);
    // The storage a call or an operation allocates: one heap object per
    // site, typed by the one pointer type its result is cast to.
    Object heapSite(Operation *site, cir::FuncOp f);
    // The Itanium ABI's dynamic cast to a pointer to `want` (void: the
    // most derived object): a subobject of that type of the object the
    // source points into, any one.
    void dynamicCast(Node src, Node dst, Type want);
    // The offsets of a type's record subobjects of type `want` (null: of
    // any type).
    void recordStarts(Type t, Type want, uint64_t base, std::vector<uint64_t> &out, unsigned depth = 0);
};

uint64_t PointsTo::Builder::sizeOf(Type t) {
    if (!t) return 0;
    auto it = sizes.find(t);
    if (it != sizes.end()) return it->second;
    uint64_t n = 0;
    if (auto r = dyn_cast<cir::RecordType>(t); r && r.isIncomplete()) n = 0;
    else if (auto a = dyn_cast<cir::ArrayType>(t); a && !sizeOf(a.getElementType())) n = 0;
    else if (isa<cir::VoidType, cir::FuncType>(t)) n = 0;
    else if (isa<DataLayoutTypeInterface>(t) || t.isIntOrIndexOrFloat()) n = dl.getTypeSize(t).getFixedValue();
    sizes[t] = n;
    return n;
}

uint64_t PointsTo::Builder::memberOffset(cir::RecordType r, unsigned i) {
    if (r.isUnion()) return 0;
    auto [it, fresh] = memberOffsets.try_emplace({Type(r), i}, 0);
    if (fresh) it->second = r.getElementOffset(dl, i);
    return it->second;
}

Type PointsTo::Builder::bytesOfUnion(Type t) {
    auto r = dyn_cast<cir::RecordType>(t);
    if (!r || r.isIncomplete() || !r.isUnion()) return t;
    cir::ArrayType bytes;
    for (Type m : r.getMembers()) {
        if (auto a = dyn_cast<cir::ArrayType>(m)) {
            auto e = dyn_cast<cir::IntType>(a.getElementType());
            if (!e || e.getWidth() != 8) return t;
            if (!bytes || sizeOf(a) > sizeOf(bytes)) bytes = a;
            continue;
        }
        if (!emptyClass(dyn_cast<cir::RecordType>(m))) return t;
    }
    return bytes ? Type(bytes) : t;
}

bool PointsTo::Builder::spread(cir::ArrayType a, bool vtable) {
    if (vtable) return true;
    auto e = dyn_cast<cir::IntType>(a.getElementType());
    return e && e.getWidth() == 8 && sizeOf(a) <= spreadBytes();
}

void PointsTo::Builder::fieldsOf(Type t, uint64_t base, bool vtable, std::vector<uint64_t> &out, unsigned depth) {
    if (depth > 32) return;
    t = bytesOfUnion(t);  // storage of bytes, laid out as its array
    if (auto a = dyn_cast<cir::ArrayType>(t)) {
        const uint64_t es = sizeOf(a.getElementType()), size = sizeOf(a);
        if (!es || !spread(a, vtable)) return fieldsOf(a.getElementType(), base, vtable, out, depth + 1);
        if (es == 1) {
            for (uint64_t off = 0; off < size; off += kCell) out.push_back(base + off);
            return;
        }
        for (uint64_t off = 0; off < size; off += es) fieldsOf(a.getElementType(), base + off, vtable, out, depth + 1);
        return;
    }
    // Any other union's members overlap, laid out each its own way: its
    // bytes are one location.
    if (auto r = dyn_cast<cir::RecordType>(t); r && !r.isIncomplete() && !r.isUnion()) {
        for (unsigned i = 0; i < r.getNumElements(); ++i)
            fieldsOf(r.getElementType(i), base + memberOffset(r, i), vtable, out, depth + 1);
        return;
    }
    out.push_back(base);
}

int64_t PointsTo::Builder::normalize(Type t, int64_t off, bool vtable) {
    if (off < 0) return Solver::kNoOffset;
    const uint64_t size = sizeOf(t);
    if (size && uint64_t(off) >= size) return Solver::kNoOffset;
    int64_t base = 0;
    for (unsigned depth = 0; t && depth < 32; ++depth) {
        t = bytesOfUnion(t);
        if (auto a = dyn_cast<cir::ArrayType>(t)) {
            const uint64_t es = sizeOf(a.getElementType());
            if (!es) break;
            if (spread(a, vtable)) {
                if (es == 1) break;  // a byte of storage: its cell is the field at or before it
                base += off / es * es;
            }
            off %= es;
            t = a.getElementType();
            continue;
        }
        auto r = dyn_cast<cir::RecordType>(t);
        if (!r || r.isIncomplete()) break;
        if (r.isUnion()) return base;  // one location
        bool found = false;
        for (unsigned i = 0; i < r.getNumElements(); ++i) {
            const uint64_t mo = memberOffset(r, i), ms = sizeOf(r.getElementType(i));
            if (uint64_t(off) >= mo && uint64_t(off) < mo + ms) {
                base += mo;
                off -= mo;
                t = r.getElementType(i);
                found = true;
                break;
            }
        }
        if (!found) break;  // padding: the byte as it is
    }
    return base + off;
}

std::pair<uint64_t, uint64_t> PointsTo::Builder::spreadAt(Type t, uint64_t off, bool vtable) {
    // The subobjects on the way down that begin at one offset are one
    // chain; its outermost is the largest subobject that begins there.
    uint64_t base = 0, chainBegin = 0, chainEnd = sizeOf(t);
    // A union of bytes is laid out as storage of bytes, but a pointer into
    // it is not an element of its array (a pointer to the union made one to
    // bytes): a move from it is not kept in the union.
    for (unsigned depth = 0; t && depth < 32; ++depth) {
        if (auto a = dyn_cast<cir::ArrayType>(t)) {
            const uint64_t es = sizeOf(a.getElementType());
            if (!es) return {0, 0};
            if (spread(a, vtable)) {
                if (base == chainBegin) return {chainBegin, chainEnd};
                return {base, base + sizeOf(a)};
            }
            off %= es;
            t = a.getElementType();
            continue;
        }
        auto r = dyn_cast<cir::RecordType>(t);
        if (!r || r.isIncomplete() || r.isUnion()) return {0, 0};
        bool found = false;
        for (unsigned i = 0; i < r.getNumElements(); ++i) {
            const uint64_t mo = memberOffset(r, i), ms = sizeOf(r.getElementType(i));
            if (off >= mo && off < mo + ms) {
                if (mo != 0) {
                    chainBegin = base + mo;
                    chainEnd = base + mo + ms;
                }
                base += mo;
                off -= mo;
                t = r.getElementType(i);
                found = true;
                break;
            }
        }
        if (!found) return {0, 0};
    }
    return {0, 0};
}

Layout PointsTo::Builder::layoutOf(Type t, bool vtable) {
    Layout l;
    l.normalize = [this, t, vtable](int64_t off) { return normalize(t, off, vtable); };
    l.spread = [this, t, vtable](uint64_t off) { return spreadAt(t, off, vtable); };
    return l;
}

Object PointsTo::Builder::typedObject(Type t, std::string name, bool vtable) {
    if (runtimeType(t)) return s.addOpaqueObject(std::move(name), /*everyOffset=*/true);
    const uint64_t size = sizeOf(t);
    if (!size) return s.addOpaqueObject(std::move(name));
    std::vector<uint64_t> fields;
    fieldsOf(t, 0, vtable, fields);
    const Object o = s.addObject(fields, size, std::move(name), layoutOf(t, vtable));
    types[o] = t;
    return o;
}

Object PointsTo::Builder::heapObject(Type t, std::string name) {
    if (runtimeType(t)) return s.addOpaqueObject(std::move(name), /*everyOffset=*/true);
    const uint64_t size = sizeOf(t);
    if (!size) return s.addOpaqueObject(std::move(name));
    std::vector<uint64_t> fields;
    fieldsOf(t, 0, false, fields);
    Layout l;
    l.normalize = [this, t, size](int64_t off) {
        return off < 0 ? Solver::kNoOffset : normalize(t, off % int64_t(size), false);
    };
    l.spread = [this, t, size](uint64_t off) { return spreadAt(t, off % size, false); };
    const Object o = s.addObject(fields, 0, std::move(name), l);
    types[o] = t;
    return o;
}

Node PointsTo::Builder::temporary(Operation *op, Type t) {
    auto [it, fresh] = temporaries.try_emplace(op, 0);
    if (fresh) it->second = typedObject(t, "a record value");
    const Node n = node(op->getResult(0));
    s.addressOf(n, s.firstLocation(it->second));
    return n;
}

Object PointsTo::Builder::globalObject(StringRef sym) {
    auto it = globals.find(sym);
    if (it != globals.end()) return it->second;
    auto g = symbolIn<cir::GlobalOp>(module, sym);
    // A global alias is its aliasee: one object.
    if (g)
        if (auto a = g->getAttrOfType<FlatSymbolRefAttr>("aliasee"); a && a.getValue() != sym) {
            const Object o = globalObject(a.getValue());
            globals[sym] = o;
            return o;
        }
    // A vtable, a construction vtable and a VTT keep their slots apart.
    const bool table = sym.starts_with("_ZTV") || sym.starts_with("_ZTC") || sym.starts_with("_ZTT");
    const Object o = typedObject(g ? g.getSymType() : Type(), "@" + sym.str(), table);
    globals[sym] = o;
    printed.push_back(o);
    return o;
}

Object PointsTo::Builder::functionObject(cir::FuncOp f) {
    auto [it, fresh] = functions.try_emplace(f, 0);
    if (fresh) {
        it->second = s.addOpaqueObject("&" + f.getSymName().str());
        functionOf[it->second] = f;
    }
    return it->second;
}

Loc PointsTo::Builder::symbolLocation(StringRef sym, ArrayAttr indices) {
    if (auto f = symbolIn<cir::FuncOp>(module, sym)) return s.firstLocation(functionObject(f));
    const Object o = globalObject(sym);
    auto g = symbolIn<cir::GlobalOp>(module, sym);
    Type t = g ? g.getSymType() : Type();
    int64_t off = 0;
    if (indices)
        for (Attribute a : indices) {
            auto ia = dyn_cast<IntegerAttr>(a);
            if (!ia) break;
            const int64_t i = ia.getInt();
            if (auto ar = dyn_cast_or_null<cir::ArrayType>(t)) {
                off += i * int64_t(sizeOf(ar.getElementType()));
                t = ar.getElementType();
            } else if (auto r = dyn_cast_or_null<cir::RecordType>(t);
                       r && !r.isIncomplete() && unsigned(i) < r.getNumElements()) {
                off += int64_t(memberOffset(r, i));
                t = r.getElementType(i);
            } else {
                off += i * 8;  // a pointer's step, of a declared global's unknown type
                t = Type();
            }
        }
    const Loc l = s.location(o, off);
    if (l != kNone) return l;
    s.collapse(o);
    return s.firstLocation(o);
}

void PointsTo::Builder::flatten(Attribute a, Type t, uint64_t base,
                                const std::function<void(uint64_t, Loc)> &at) {
    if (!a) return;
    auto members = [&](ArrayAttr elts, Type rt) {
        auto r = dyn_cast_or_null<cir::RecordType>(rt);
        for (auto [i, m] : llvm::enumerate(elts)) {
            const bool known = r && !r.isIncomplete() && i < r.getNumElements();
            flatten(m, known ? r.getElementType(i) : Type(), base + (known ? memberOffset(r, i) : 0), at);
        }
    };
    if (auto gv = dyn_cast<cir::GlobalViewAttr>(a)) return at(base, symbolLocation(gv.getSymbol().getValue(), gv.getIndices()));
    if (auto vt = dyn_cast<cir::VTableAttr>(a)) return members(vt.getData(), vt.getType());
    if (auto ti = dyn_cast<cir::TypeInfoAttr>(a)) return members(ti.getData(), ti.getType());
    if (auto cr = dyn_cast<cir::ConstRecordAttr>(a)) return members(cr.getMembers(), cr.getType());
    if (auto ca = dyn_cast<cir::ConstArrayAttr>(a)) {
        auto ar = dyn_cast<cir::ArrayType>(ca.getType());
        const uint64_t es = ar ? sizeOf(ar.getElementType()) : 0;
        if (auto elts = dyn_cast<ArrayAttr>(ca.getElts()))
            for (auto [i, m] : llvm::enumerate(elts)) flatten(m, ar ? ar.getElementType() : Type(), base + i * es, at);
        return;
    }
    if (auto ma = dyn_cast<cir::MethodAttr>(a))
        if (auto sym = ma.getSymbol()) at(base, symbolLocation(sym->getValue(), ArrayAttr()));
}

void PointsTo::Builder::global(cir::GlobalOp g) {
    const StringRef sym = g.getSymName();
    const Object o = globalObject(sym);
    if (auto init = g.getInitialValue())
        flatten(*init, g.getSymType(), 0, [&](uint64_t off, Loc l) {
            Loc at = s.location(o, int64_t(off));
            if (at == kNone) {
                s.collapse(o);
                at = s.firstLocation(o);
            }
            s.addressOf(s.contents(at), l);
        });
    // A global placed in a section of its own, or kept by llvm.used, is
    // found by code that walks the section or the list, in any file.
    auto section = g->getAttrOfType<StringAttr>("section");
    if (section && section.getValue() != "llvm.metadata")
        root(o, "the global " + sym.str() + ", in the section " + section.getValue().str() + ", may hold it");
    else if (sym == "llvm.used" || sym == "llvm.compiler.used") {
        const std::string why = "the global " + sym.str() + ", which the program keeps for the linker, may hold it";
        if (!topologyQuery || !g.getInitialValue()) {
            root(o, why);
        } else {
            // The shim keeps its operations for the passes, not for other
            // code. Any other function it keeps with [[gnu::used]] for a
            // pass to call has to be exempt here as well, or every queue is
            // the outside's.
            g.getInitialValue()->walk([&](cir::GlobalViewAttr v) {
                const StringRef kept = v.getSymbol().getValue();
                auto fn = symbolIn<cir::FuncOp>(module, kept);
                if (fn && (getSemanticKind(fn) != SemanticOpKind::Unknown || isEntryPoint(fn))) return;
                s.addressOf(handed(why), symbolLocation(kept, ArrayAttr()));
            });
        }
    }
    if (topologyQuery && !assembly) assembly = assemblyOf(module);
    if (topologyQuery && !assembly->empty() && assemblyNames(*assembly, sym)) root(o, "assembly names the global " + sym.str());
    // The C++ ABI's data, a vtable, a type_info and its name, a VTT, only
    // declared here, is a read-only table of the library's functions and
    // data: no root, and what it holds is the library's.
    const bool abiData =
        sym.starts_with("_ZTV") || sym.starts_with("_ZTI") || sym.starts_with("_ZTS") || sym.starts_with("_ZTT");
    if (!g.isDeclaration() && (sym.starts_with("_ZTV") || sym.starts_with("_ZTC"))) {
        moduleVtables.insert(o);
        // The program reads a vtable only by the C++ ABI's reads
        // (docs/lifting.md, "A vtable is read only by the C++ ABI").
        if (cxx) s.table(o);
    }
    if (g.isDeclaration() && sym.starts_with("_ZTV")) declaredTables.insert(o);
    if (g.isDeclaration() && abiData) {
        readOnly.insert(o);
        s.readOnly(o);
        for (auto &[off, l] : s.fieldsOf(o)) s.addressOf(s.contents(l), abi);
    } else if (g.isDeclaration()) {
        root(o, "the global " + sym.str() + ", which is only declared here, may hold it");
    } else if (topologyQuery && runtimeFiles.contains(g)) {
        // The runtime's own variables (a thread's hazard record) are used by
        // its code alone, whichever file's copy of that runs.
    } else if (symbolElsewhere(sym, g.getLinkage(), /*function=*/false)) {
        root(o, "the global " + sym.str() + ", which " +
                    (world->names(sym) ? "a file linked with this one names" : "another file of the program may name") +
                    ", may hold it");
    }
    // Nobody writes into a constant (a string literal, a vtable defined
    // here): the front end marks one only when nothing initialises it at
    // run time, and a write into it is undefined (docs/lifting.md, "The
    // program is free of undefined behaviour"). Neither the outside nor a
    // store of the module's adds to what it holds.
    if (g.getConstant() && !g.isDeclaration()) {
        readOnly.insert(o);
        s.readOnly(o);
        constants.insert(o);
        if (sym.starts_with("_ZTI")) typeInfos.insert(o);
    }
}

void PointsTo::Builder::link(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results) {
    Block &entry = g.getBody().front();
    const std::optional<unsigned> self = thisArg(g);
    for (auto [i, a] : llvm::enumerate(args)) {
        const Node p = i < entry.getNumArguments() ? node(entry.getArgument(i)) : vararg(g);
        if (self && i == *self) {
            // A member function's object: an object of its class, or, for a
            // constructor, where one is built.
            auto pt = cast<cir::PointerType>(entry.getArgument(i).getType());
            auto c = cast<cir::RecordType>(pt.getPointee());
            if (g.isCxxConstructor()) {
                constructs(a, c);
            } else if (filtered(c)) {
                filter(a, p, c);
                continue;
            }
        }
        s.copy(a, p);
    }
    for (Node r : results) s.copy(ret(g), r);
}

std::optional<unsigned> PointsTo::Builder::thisArg(cir::FuncOp g) {
    auto [it, fresh] = thisArgs.try_emplace(g);
    if (!fresh) return it->second;
    if (!cxx || g.getBody().empty()) return std::nullopt;
    // The argument the front end stores into its `this` slot, a pointer to
    // a record of which the function is a member.
    Block &entry = g.getBody().front();
    for (Operation &op : entry) {
        auto st = dyn_cast<cir::StoreOp>(&op);
        if (!st) continue;
        auto a = dyn_cast<BlockArgument>(st.getValue());
        auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!a || !slot || slot.getName() != "this") continue;
        auto pt = dyn_cast<cir::PointerType>(a.getType());
        auto c = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        // A constructor's is its object whatever its name demangles to (a
        // lambda's class is named by where it is, its functions by where
        // it is used).
        if (c && c.getName() && (g.isCxxConstructor() || isMemberOf(g, c))) thisArgs[g] = a.getArgNumber();
        break;
    }
    return thisArgs[g];
}

int64_t PointsTo::Builder::addressPointOffset(llvm::StringRef sym, int64_t index, int64_t slot) {
    auto g = symbolIn<cir::GlobalOp>(module, sym);
    auto r = g ? dyn_cast<cir::RecordType>(g.getSymType()) : cir::RecordType();
    int64_t off = slot * 8;
    if (r && !r.isIncomplete() && unsigned(index) < r.getNumElements()) off += int64_t(memberOffset(r, index));
    return off;
}

void PointsTo::Builder::addAddressPoint(llvm::StringRef sym, int64_t off) {
    if (!sym.starts_with("_ZTV") && !sym.starts_with("_ZTC")) return;
    auto g = symbolIn<cir::GlobalOp>(module, sym);
    if (!g || g.isDeclaration() || off < 0) return;
    auto &points = addressPoints[globalObject(sym)];
    if (!llvm::is_contained(points, uint64_t(off))) points.push_back(uint64_t(off));
}

cir::RecordType PointsTo::Builder::vtableClass(Object o) {
    auto it = vtableStorers.find(o);
    if (it == vtableStorers.end() || it->second.size() != 1) return cir::RecordType();
    return it->second.front();
}

bool PointsTo::Builder::vptrMay(Loc l, cir::RecordType c, uint64_t slot) {
    // The outside's, the C++ ABI's, anything of no known layout: as before.
    if (l == s.anything || isMade(l) || l == abi || l == runtimeStorage) return true;
    const Object o = s.objectOf(l);
    if (declaredTables.contains(o)) return true;
    if (!moduleVtables.contains(o)) return types.find(o) == types.end();
    // A vtable group defined here: a vptr points at an address point of one
    // of its vtables, and the slot lies within that vtable.
    if (!s.isCollapsed(o)) {
        const uint64_t off = s.offsetOf(l);
        auto ap = addressPoints.find(o);
        if (ap != addressPoints.end() && !llvm::is_contained(ap->second, off)) return false;
        auto t = types.find(o);
        auto r = t != types.end() ? dyn_cast<cir::RecordType>(t->second) : cir::RecordType();
        if (r && !r.isIncomplete())
            for (unsigned i = 0; i < r.getNumElements(); ++i) {
                const uint64_t mo = memberOffset(r, i), ms = sizeOf(r.getElementType(i));
                if (off >= mo && off < mo + ms && off + (slot + 1) * 8 > mo + ms) return false;
            }
    }
    // Of a class derived from the call's, when the group's class is known.
    cir::RecordType v = vtableClass(o);
    return !v || sameClass(v, c) || mayContain(v, c, /*storage=*/false);
}

bool PointsTo::Builder::emptyClass(cir::RecordType c) {
    if (!c || c.isIncomplete() || c.isUnion()) return false;
    return llvm::all_of(c.getMemberKinds(), [](cir::RecordMemberKind k) {
        return k == cir::RecordMemberKind::Pad || k == cir::RecordMemberKind::Empty;
    });
}

bool PointsTo::Builder::mayContain(Type t, cir::RecordType c, bool storage, unsigned depth) {
    if (!t || depth > 24 || sameClass(t, c)) return true;
    if (auto a = dyn_cast<cir::ArrayType>(t)) {
        auto i = dyn_cast<cir::IntType>(a.getElementType());
        return (storage && i && i.getWidth() == 8 && sizeOf(t) >= sizeOf(c)) ||
               mayContain(a.getElementType(), c, storage, depth + 1);
    }
    auto r = dyn_cast<cir::RecordType>(t);
    if (!r) return false;
    if (r.isIncomplete()) return true;
    for (Type m : r.getMembers())
        if (mayContain(m, c, storage, depth + 1)) return true;
    return false;
}

bool PointsTo::Builder::fits(Type t, uint64_t off, cir::RecordType c, bool storage, unsigned depth) {
    if (!t || depth > 32) return true;
    if (off == 0 && sameClass(t, c)) return true;
    if (auto a = dyn_cast<cir::ArrayType>(t)) {
        const uint64_t es = sizeOf(a.getElementType());
        if (!es) return true;
        auto i = dyn_cast<cir::IntType>(a.getElementType());
        if (storage && i && i.getWidth() == 8) return off + sizeOf(c) <= sizeOf(t);  // storage of bytes
        return fits(a.getElementType(), off % es, c, storage, depth + 1);
    }
    auto r = dyn_cast<cir::RecordType>(t);
    if (!r) return false;
    if (r.isIncomplete()) return true;
    // A union is one location, which stands for every byte of it: any of
    // its members may hold the class anywhere.
    if (r.isUnion()) {
        for (Type m : r.getMembers())
            if (mayContain(m, c, storage, depth + 1)) return true;
        return false;
    }
    for (unsigned i = 0; i < r.getNumElements(); ++i) {
        const uint64_t mo = memberOffset(r, i), ms = sizeOf(r.getElementType(i));
        if (off >= mo && off < mo + ms) return fits(r.getElementType(i), off - mo, c, storage, depth + 1);
    }
    return true;  // padding: nothing known
}

unsigned PointsTo::Builder::classOf(cir::RecordType c) {
    auto it = classIds.find(c);
    if (it != classIds.end()) return it->second;
    unsigned id = nextClass;
    if (c.getName()) id = classByName.try_emplace(classKey(c), nextClass).first->second;
    if (id == nextClass) ++nextClass;
    classRecord.try_emplace(id, c);
    return classIds[c] = id;
}

bool PointsTo::Builder::mayBe(Loc l, cir::RecordType c, bool bytes) {
    if (l == s.anything || isMade(l) || l == abi || l == runtimeStorage) return true;
    const unsigned id = classOf(c);
    if (constructed.contains({id, l})) return true;
    const Object o = s.objectOf(l);
    if (anyClass.contains(o)) return true;
    // One location now stands for all of it, and for all that was made there.
    if (s.isCollapsed(o) && constructedIn.contains({id, o})) return true;
    if (functionOf.count(o)) return false;
    // A type_info defined here is an object of a class derived from
    // std::type_info (one of the C++ ABI's), of which ClangIR gives no
    // record: std::type_info's or one of the ABI's classes.
    if (typeInfos.contains(o)) {
        const std::string k = c.getName() ? classKey(c) : std::string();
        return k == "std::type_info" || StringRef(k).starts_with("__cxxabiv1::");
    }
    auto t = types.find(o);
    // Storage of no known layout may hold anything, unless `bytes` is false:
    // then, as storage of bytes, only what was constructed there (above).
    if (t == types.end()) return bytes;
    // A constant's bytes are no storage for an object of the program's: it
    // holds the objects its type declares and no other.
    // Without `bytes`, storage of bytes holds no object of the class but
    // where the module constructed one (above).
    const bool storage = bytes && !constants.contains(o);
    if (s.isCollapsed(o)) return mayContain(t->second, c, storage);
    if (!bytes) return fits(t->second, s.offsetOf(l), c, storage);
    auto [it, fresh] = layoutSays.try_emplace({id, l}, false);
    if (fresh) it->second = fits(t->second, s.offsetOf(l), c, storage);
    return it->second;
}

void PointsTo::Builder::filter(Node src, Node dst, cir::RecordType c) { s.filter(src, dst, classOf(c)); }

bool PointsTo::Builder::addParts(Type t, uint64_t base, std::vector<std::pair<unsigned, uint64_t>> &out,
                                 unsigned depth) {
    if (depth > 32) return false;
    if (auto a = dyn_cast<cir::ArrayType>(t)) {
        Type e = a.getElementType();
        while (auto inner = dyn_cast<cir::ArrayType>(e)) e = inner.getElementType();
        if (!isa<cir::RecordType>(e)) return true;
        const uint64_t es = sizeOf(a.getElementType());
        for (uint64_t i = 0; i < a.getSize(); ++i)
            if (!addParts(a.getElementType(), base + i * es, out, depth + 1)) return false;
        return true;
    }
    auto r = dyn_cast<cir::RecordType>(t);
    if (!r || r.isIncomplete()) return true;
    if (out.size() >= kParts) return false;
    out.push_back({classOf(r), base});
    for (unsigned i = 0; i < r.getNumElements(); ++i)
        if (!addParts(r.getElementType(i), base + (r.isUnion() ? 0 : memberOffset(r, i)), out, depth + 1)) return false;
    return true;
}

const std::vector<std::pair<unsigned, uint64_t>> &PointsTo::Builder::partsOf(Type t) {
    if (auto it = parts.find(t); it != parts.end()) return it->second;
    std::vector<std::pair<unsigned, uint64_t>> out;
    if (!addParts(t, 0, out, 0)) out.clear();
    return parts[t] = std::move(out);
}

void PointsTo::Builder::constructs(Node self, Type t, bool conversion) {
    s.onLocation(self, [this, t, conversion](Loc l) {
        const bool known = l != s.anything && !isMade(l) && l != abi && l != runtimeStorage;
        // A conversion stands for a placement new, which makes no object
        // in a constant; a type_info's is the conversion to its own class.
        if (known && conversion && constants.contains(s.objectOf(l)) && !typeInfos.contains(s.objectOf(l))) return;
        // What filters held back at that location passes now.
        auto made = [&](unsigned id, Loc at) {
            if (constructed.insert({id, at}).second) s.allow(id, at);
        };
        const auto &within = partsOf(t);
        if (!known) {
            if (auto c = dyn_cast<cir::RecordType>(t)) made(classOf(c), l);
            return;
        }
        const Object o = s.objectOf(l);
        if (within.empty()) anyClass.insert(o);  // asked again by releaseHeld
        for (auto [part, off] : within) {
            constructedIn.insert({part, o});
            if (const Loc at = s.location(o, int64_t(s.offsetOf(l) + off)); at != kNone) made(part, at);
        }
    });
}

bool PointsTo::Builder::addDistances() {
    bool added = false;
    for (auto [a, b, d] : distances) {
        for (auto [from, other] : {std::pair{a, b}, std::pair{b, a}}) {
            llvm::DenseSet<Object> both;
            for (Loc l : s.pointsTo(other))
                if (l != s.anything) both.insert(s.objectOf(l));
            llvm::SmallVector<Loc, 8> only;
            for (Loc l : s.pointsTo(from))
                if (l == s.anything || !both.contains(s.objectOf(l))) only.push_back(l);
            for (Loc l : only)
                if (distanceHolds.insert({d, l}).second) {
                    s.addressOf(d, l);
                    added = true;
                }
        }
    }
    return added;
}

unsigned PointsTo::Builder::lowBits(Value v) {
    auto constant = [](Value c) -> std::optional<uint64_t> {
        auto k = c.getDefiningOp<cir::ConstantOp>();
        auto i = k ? dyn_cast<cir::IntAttr>(k.getValue()) : cir::IntAttr();
        if (!i || i.getValue().getActiveBits() > 63) return std::nullopt;
        return i.getValue().getZExtValue();
    };
    while (auto c = v.getDefiningOp<cir::CastOp>()) {
        if (c.getKind() != cir::CastKind::integral) return 64;
        v = c.getSrc();
    }
    std::optional<uint64_t> mask;
    if (auto a = v.getDefiningOp<cir::AndOp>()) {
        mask = constant(a.getRhs());
        if (!mask) mask = constant(a.getLhs());
    } else if (auto r = v.getDefiningOp<cir::RemOp>()) {
        mask = constant(r.getRhs());
        if (mask && !llvm::isPowerOf2_64(*mask)) mask.reset();
        if (mask) --*mask;
    }
    // Of the address itself, not of what a shift moved down.
    Value from = v.getDefiningOp() && mask ? v.getDefiningOp()->getOperand(0) : Value();
    while (from && from.getDefiningOp<cir::CastOp>()) {
        auto c = from.getDefiningOp<cir::CastOp>();
        if (c.getKind() == cir::CastKind::ptr_to_int) return 64 - llvm::countl_zero(*mask);
        from = c.getSrc();
    }
    return 64;
}

unsigned PointsTo::Builder::alignedBits(Object o) {
    if (alignments.empty()) {
        for (cir::GlobalOp g : module.getOps<cir::GlobalOp>())
            if (auto a = g.getAlignment()) alignments[globalObject(g.getSymName())] = llvm::Log2_64(*a);
        for (auto &[op, slot] : allocas) alignments[slot] = llvm::Log2_64(cast<cir::AllocaOp>(op).getAlignment());
    }
    return alignments.lookup(o);
}

bool PointsTo::Builder::addDecisions() {
    if (programExposed == kNone) return false;
    llvm::DenseSet<Object> converted;
    for (Loc l : s.pointsTo(programExposed))
        if (l != s.anything && !isMade(l)) converted.insert(s.objectOf(l));
    bool added = false;
    for (auto &[value, op] : decisions) {
        const Node v = node(value);
        const unsigned kept = lowBits(value);
        llvm::SmallVector<Loc, 8> told;
        for (Loc l : s.pointsTo(v))
            if (l != s.anything && converted.contains(s.objectOf(l)) &&
                alignedBits(s.objectOf(l)) < kept && decided.insert({v, l}).second)
                told.push_back(l);
        if (told.empty()) continue;
        visiting = op;
        const Node outsides =
            handed(where(op->getParentOfType<cir::FuncOp>()) + " decides by the bits of a value that may point to it");
        for (Loc l : told) s.addressOf(outsides, l);
        added = true;
    }
    return added;
}

bool PointsTo::Builder::releaseHeld() {
    // A location held back passes later if its object has collapsed since
    // (a construction there passes it at once).
    return s.recheckHeld();
}

Node PointsTo::Builder::madeValues() {
    if (madeNode == kNone) {
        madeNode = s.addNode();
        s.addressOf(madeNode, made);
    }
    return madeNode;
}

Node PointsTo::Builder::runtime() {
    if (runtimeNode == kNone) {
        // What the runtime is handed and its own storage, which holds any
        // of it.
        runtimeNode = s.addNode();
        s.addressOf(runtimeNode, runtimeStorage);
        s.copy(runtimeNode, s.contents(runtimeStorage));
        s.copy(s.contents(runtimeStorage), runtimeNode);
    }
    return runtimeNode;
}

Node PointsTo::Builder::threads() {
    if (threadsNode == kNone) threadsNode = s.addNode();
    return threadsNode;
}

void PointsTo::Builder::expose(Loc l) {
    if (l == s.anything) {
        outsideAnything = true;
        return;
    }
    const Object o = s.objectOf(l);
    if (auto it = functionOf.find(o); it != functionOf.end()) return exposeFunction(cast<cir::FuncOp>(it->second));
    // Of an object of a class only the program's files have code for, the
    // outside reads and writes only the base subobjects of classes it can
    // name; it reaches the rest only through virtual calls into the
    // module's code, which are analysed (docs/lifting.md, "The outside
    // reads a program-only object only through classes it can name"). A
    // member it is handed on its own it reads, that member alone.
    const auto *ranges = s.isCollapsed(o) ? nullptr : outsideRanges(o);
    auto within = [&](uint64_t off) {
        return llvm::any_of(*ranges, [&](auto &r) { return off >= r.first && off < r.second; });
    };
    auto typed = [&](Loc m) {
        auto t = types.find(o);
        return t != types.end() && !s.isCollapsed(o) ? typedPointerAt(t->second, s.offsetOf(m)) : cir::RecordType();
    };
    // The outside reads it, and may write into it anything it makes; a
    // pointer it reads as one to a class goes on as one, anything else as
    // raw memory.
    if (cir::RecordType c = typed(l))
        handAs(s.contents(l), c);
    else
        s.copy(s.contents(l), outsideBytes);
    if (!readOnly.contains(o)) s.addressOf(s.contents(l), made);
    // A part it is handed: the outermost subobject around it of a class
    // the outside can name, whatever starts there, since the outside may
    // reach a struct from its first member (pointer-interconvertible,
    // [basic.compound]) or a containing object from a member by
    // container_of; the program-only classes' own members it does not reach
    // from it.
    if (ranges)
        if (auto t = types.find(o); t != types.end())
            if (auto around = nameableAround(t->second, s.offsetOf(l))) grantRange(o, around->first, around->second);
    if (ranges && !within(s.offsetOf(l))) return;
    // A pointer into an allocation reaches all of it: a base class's to the
    // derived object by a static_cast ([expr.static.cast]), a member's to
    // the struct that holds it (container_of).
    llvm::SmallVector<Loc, 8> all;
    for (auto &[off, m] : s.fieldsOf(o)) all.push_back(m);
    for (Loc m : all)
        if (m != l && (!ranges || within(s.offsetOf(m)))) s.addressOf(outside, m);
}

void PointsTo::Builder::exposeAll(Loc l) {
    if (l == s.anything) {
        outsideAnything = true;
        return;
    }
    const Object o = s.objectOf(l);
    if (functionOf.count(o)) return;  // expose() has it
    // Raw memory: every byte of the allocation, read and written, and what
    // its cells hold as raw memory too.
    s.copy(s.contents(l), outsideBytes);
    if (!readOnly.contains(o)) s.addressOf(s.contents(l), made);
    llvm::SmallVector<Loc, 8> all;
    for (auto &[off, m] : s.fieldsOf(o)) all.push_back(m);
    for (Loc m : all)
        if (m != l) s.addressOf(outsideBytes, m);
}

bool PointsTo::Builder::programOnlyClass(cir::RecordType c) {
    if (!c || !c.getName()) return false;
    const std::string k = classKey(c);
    StringRef n(k);
    if (n.contains("decltype")) return false;
    if (n.contains("(anonymousnamespace)")) return true;
    const bool wholeProgram = world && !world->linked() && !world->openWorld();
    if (!wholeProgram) return false;
    // A closure is "(lambda at ...)", or "f::$_0" for one in a function.
    for (size_t i = n.find("$_"); i != StringRef::npos; i = n.find("$_", i + 1))
        if (i + 2 < n.size() && llvm::isDigit(n[i + 2])) return true;
    return n.contains("(lambda") || n.contains("(unnamed") || n.contains(")::");
}

void PointsTo::Builder::basesWithin(cir::RecordType c, uint64_t off,
                                    llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2> &out, unsigned depth) {
    if (!programOnlyClass(c)) {
        out.push_back({off, off + sizeOf(c)});
        return;
    }
    if (depth > 16) return;
    if (auto it = basesOf.find(classKey(c)); it != basesOf.end())
        for (auto &[b, k] : it->second) basesWithin(b, off + k, out, depth + 1);
}

const llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2> *PointsTo::Builder::outsideRanges(Object o) {
    if (!basesKnown) {
        basesKnown = true;
        module.walk([&](cir::BaseClassAddrOp b) {
            auto d = dyn_cast<cir::PointerType>(b.getDerivedAddr().getType());
            auto r = dyn_cast<cir::PointerType>(b->getResult(0).getType());
            auto dc = d ? dyn_cast<cir::RecordType>(d.getPointee()) : cir::RecordType();
            auto bc = r ? dyn_cast<cir::RecordType>(r.getPointee()) : cir::RecordType();
            if (!dc || !bc) return;
            const uint64_t off = b.getOffset().getZExtValue();
            auto &v = basesOf[classKey(dc)];
            for (auto &e : v)
                if (classKey(e.first) == classKey(bc) && e.second == off) return;
            v.push_back({bc, off});
        });
    }
    auto [it, fresh] = rangesOf.try_emplace(o);
    if (fresh)
        if (auto t = types.find(o); t != types.end())
            if (auto c = dyn_cast<cir::RecordType>(t->second); c && !c.isIncomplete() && programOnlyClass(c)) {
                llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2> r;
                basesWithin(c, 0, r, 0);
                it->second = r;
            }
    // No base the outside can name found: it may know the object by a class
    // the module's conversions do not show, so it reads all of it.
    if (it->second && it->second->empty()) it->second.reset();
    return it->second ? &*it->second : nullptr;
}

void PointsTo::Builder::handAs(Node from, cir::RecordType c) {
    auto [it, fresh] = handedAs.try_emplace(Type(c), kNone);
    if (fresh) {
        it->second = s.addNode();
        s.onLocation(it->second, [this, c](Loc l) { grantExtent(l, c); });
        s.copy(it->second, outside);
    }
    s.copy(from, it->second);
}

void PointsTo::Builder::grantExtent(Loc l, cir::RecordType c) {
    if (l == s.anything || isMade(l)) return;
    const Object o = s.objectOf(l);
    if (s.isCollapsed(o) || functionOf.count(o)) return;
    const auto *ranges = outsideRanges(o);
    if (!ranges) return;  // not a program-only object: all of it already
    // The class's bytes at the location: the outside knows where its members
    // lie, so it reads and writes them, and reaches the rest of the
    // allocation from them as from a base.
    grantRange(o, s.offsetOf(l), s.offsetOf(l) + sizeOf(c));
    if (auto t = types.find(o); t != types.end())
        if (auto around = nameableAround(t->second, s.offsetOf(l))) grantRange(o, around->first, around->second);
}

void PointsTo::Builder::grantRange(Object o, uint64_t begin, uint64_t end) {
    auto &r = *rangesOf[o];
    if (llvm::any_of(r, [&](auto &x) { return x.first <= begin && end <= x.second; })) return;
    r.push_back({begin, end});
    llvm::SmallVector<Loc, 8> in;
    for (auto &[off, m] : s.fieldsOf(o))
        if (off >= begin && off < end) in.push_back(m);
    for (Loc m : in) s.addressOf(outside, m);
}

std::optional<std::pair<uint64_t, uint64_t>> PointsTo::Builder::nameableAround(Type t, uint64_t off) {
    uint64_t base = 0;
    for (unsigned depth = 0; t && depth < 32; ++depth) {
        if (auto a = dyn_cast<cir::ArrayType>(t)) {
            const uint64_t es = sizeOf(a.getElementType());
            if (!es) return std::nullopt;
            base += off / es * es;
            off %= es;
            t = a.getElementType();
            continue;
        }
        auto r = dyn_cast<cir::RecordType>(t);
        if (!r || r.isIncomplete()) return std::nullopt;
        if (!programOnlyClass(r)) return std::make_pair(base, base + sizeOf(r));
        if (r.isUnion()) return std::nullopt;
        bool found = false;
        for (unsigned i = 0; i < r.getNumElements(); ++i) {
            const uint64_t mo = memberOffset(r, i), ms = sizeOf(r.getElementType(i));
            if (off >= mo && off < mo + ms) {
                base += mo;
                off -= mo;
                t = r.getElementType(i);
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    return std::nullopt;
}

cir::RecordType PointsTo::Builder::typedPointerAt(Type t, uint64_t off) {
    for (unsigned depth = 0; t && depth < 32; ++depth) {
        if (auto a = dyn_cast<cir::ArrayType>(t)) {
            const uint64_t es = sizeOf(a.getElementType());
            if (!es) return {};
            off %= es;
            t = a.getElementType();
            continue;
        }
        if (auto r = dyn_cast<cir::RecordType>(t)) {
            if (r.isIncomplete() || r.isUnion()) return {};  // raw memory to the outside
            bool found = false;
            for (unsigned i = 0; i < r.getNumElements(); ++i) {
                const uint64_t mo = memberOffset(r, i), ms = sizeOf(r.getElementType(i));
                if (off >= mo && off < mo + ms) {
                    off -= mo;
                    t = r.getElementType(i);
                    found = true;
                    break;
                }
            }
            if (!found) return {};
            continue;
        }
        auto p = dyn_cast<cir::PointerType>(t);
        auto pc = p ? dyn_cast<cir::RecordType>(p.getPointee()) : cir::RecordType();
        if (off == 0 && pc && !pc.isIncomplete() && !pc.isUnion()) return pc;
        return {};
    }
    return {};
}

void PointsTo::Builder::exposeFunction(cir::FuncOp g, const std::string &named) {
    if (!g || !exposedFunctions.insert(g).second || own(g)) return;
    // The outside may call it with what it makes, and names what it
    // returns. A function with no body here is the outside's own.
    const std::string why = named.empty() ? where(g) + ", whose address may reach code the pass does not see" : named;
    // "F, whose address ..., may be handed it"; "a file ... names F, which may be handed it".
    const std::string may = named.empty() ? ", may be handed it" : ", which may be handed it";
    if (named.empty()) exposureWhy[why] = g;
    Operation *was = visiting;
    visiting = nullptr;  // the remark names the function, not where it was reached
    if (isRuntime(g)) {
        s.copy(taken(why + may), runtime());
        s.copy(runtime(), handed(why + may + " or hand it back"));
        visiting = was;
        return;
    }
    if (g.getBody().empty()) {
        visiting = was;
        return;
    }
    const Node from = taken(why + may + " or hand it back");
    // A virtual function the outside reached through a vtable: it calls it
    // on an object of the function's class (a virtual call on another is
    // undefined), which the outside may hold or, for a class it could have
    // code for, make (docs/lifting.md, "The outside calls a virtual
    // function only on an object of its class").
    std::optional<unsigned> self;
    if (cxx)
        if (auto it = vtablesOf.find(g.getOperation()); it != vtablesOf.end() && !it->second.empty())
            if (auto pt = g.getNumArguments() ? dyn_cast<cir::PointerType>(g.getArgument(0).getType()) : cir::PointerType();
                pt && isa<cir::RecordType>(pt.getPointee())) {
                // A function in a vtable takes its object first.
                self = 0;
                auto c = cast<cir::RecordType>(pt.getPointee());
                // Only the program's files have code for the class: its vtables
                // and the function are the module's own (internal linkage), or
                // of vague linkage in a module that is the whole program
                // (nothing linked with it, no open world) for a class no
                // system library can have code for (docs/lifting.md).
                const bool wholeProgram = world && !world->linked() && !world->openWorld();
                auto own = [&](cir::GlobalLinkageKind k, StringRef sym, bool table) {
                    if (cir::isLocalLinkage(k)) return true;
                    if (!wholeProgram || !(cir::isLinkOnceLinkage(k) || cir::isWeakODRLinkage(k))) return false;
                    if (!table) return true;
                    if (closureNumber(sym)) return true;
                    const std::string d = pretty(sym);
                    StringRef n(d);
                    return n.consume_front("vtable for ") && moduleOnlyClass(n);
                };
                const bool madeToo = !own(g.getLinkage(), g.getSymName(), false) ||
                                     !llvm::all_of(it->second, [&](StringRef v) {
                                         auto t = symbolIn<cir::GlobalOp>(module, v);
                                         return v.starts_with("_ZTV") && t && own(t.getLinkage(), v, true);
                                     });
                if (madeToo) {
                    self.reset();
                } else {
                    const unsigned kind = nextClass++;
                    outsideThisKinds[kind] = {c, false};
                    s.filter(outside, node(g.getArgument(*self)), kind);
                }
            }
    for (BlockArgument a : g.getBody().front().getArguments())
        if (!self || a.getArgNumber() != *self) s.copy(from, node(a));
    s.copy(from, vararg(g));
    s.copy(ret(g), handed(why + may + " or hand it back"));
    visiting = was;
}

void PointsTo::Builder::unknown(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results, const std::string &at,
                                const std::string &target, Operation *site) {
    ++unknownCalls;
    if (!args.empty()) {
        // An argument that points to a class is handed as that class, unless
        // the call is handed a size too (it may copy the object's bytes);
        // any other is raw memory.
        auto c = dyn_cast_or_null<cir::CIRCallOpInterface>(site);
        bool sized = !c;
        if (c)
            for (Value v : c.getArgOperands()) sized |= isa<cir::IntType>(v.getType());
        const std::string why = at + " hands a value that may point to it to " + target;
        for (auto [i, a] : llvm::enumerate(args)) {
            cir::RecordType typed;
            if (!sized && i < c.getNumArgOperands())
                if (auto p = dyn_cast<cir::PointerType>(c.getArgOperand(i).getType()))
                    if (auto r = dyn_cast<cir::RecordType>(p.getPointee()); r && !r.isIncomplete() && !r.isUnion()) typed = r;
            s.copy(a, handed(why, bool(typed)));
            if (typed) handAs(a, typed);
        }
    }
    if (!results.empty()) {
        const Node from = taken(at + " takes a value that may point to it from " + target);
        for (Node r : results) s.copy(from, r);
    }
}

Node PointsTo::Builder::taken(const std::string &reason) {
    const std::string why = reason + at();
    auto [it, fresh] = takenNodes.try_emplace(why, kNone);
    if (fresh) {
        it->second = s.addNode();
        s.addressOf(it->second, made);
        takenWhy.push_back({it->second, why});
    }
    return it->second;
}

void PointsTo::Builder::runtimeCall(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results) {
    const Node rt = runtime();
    for (Node a : args) {
        s.copy(a, rt);
        s.loadRange(a, rt, 0);
        s.storeRange(a, rt, 0);
    }
    for (Node r : results) s.copy(rt, r);
}

void PointsTo::Builder::callFunction(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results,
                                     Operation *site, cir::FuncOp f) {
    if (isRuntime(g)) return runtimeCall(args, results);
    if (query && (own(g) || query->objectFns.contains(g))) {
        // The candidate's own functions, whose bodies the rewrite replaces:
        // a call hands them the object, and the elements go in and out by
        // value, or through what an argument that points to an element
        // points to; its constructors and destructors are walked as
        // written, and handed the object too.
        const std::optional<unsigned> self = query->self ? query->self(g) : std::nullopt;
        if (self && *self < args.size()) objectNodes.push_back(args[*self]);
        if (own(g)) {
            if (elementsNode == kNone) elementsNode = s.addNode();
            auto c = dyn_cast_or_null<cir::CIRCallOpInterface>(site);
            const std::optional<unsigned> dest = query->destination ? query->destination(g) : std::nullopt;
            const std::optional<unsigned> theirs = query->callersRing ? query->callersRing(g) : std::nullopt;
            for (auto [i, a] : llvm::enumerate(args)) {
                if (self && i == *self) continue;
                Type t = c && i < c.getNumArgOperands() ? c.getArgOperand(i).getType() : Type();
                auto pt = dyn_cast_or_null<cir::PointerType>(t);
                const bool ring = theirs && i == *theirs && pt && isa<cir::RecordType>(pt.getPointee());
                if (ring) {
                    // The caller's ring a batch moves elements from or into:
                    // they are in the cells it points to.
                    const Node cells = s.addNode();
                    std::function<void(cir::RecordType, uint64_t, unsigned)> pointers = [&](cir::RecordType r, uint64_t base,
                                                                                            unsigned depth) {
                        for (unsigned m = 0; m < r.getNumElements() && depth < 8; ++m) {
                            const uint64_t off = base + (r.isUnion() ? 0 : memberOffset(r, m));
                            if (auto in = dyn_cast<cir::RecordType>(r.getElementType(m)); in && !in.isIncomplete())
                                pointers(in, off, depth + 1);
                            if (!isa<cir::PointerType>(r.getElementType(m))) continue;
                            const Node at = s.addNode();
                            s.field(a, at, int64_t(off));
                            s.load(at, cells);
                        }
                    };
                    if (auto r = cast<cir::RecordType>(pt.getPointee()); !r.isIncomplete()) pointers(r, 0, 0);
                    if (dest && i == *dest) destinations.push_back({cells, site, static_cast<unsigned>(i), true});
                    s.loadRange(cells, elementsNode, 0);
                    s.storeRange(cells, elementsNode, 0);
                }
                if (dest && i == *dest) {
                    // An element goes out through it; its address stays
                    // here, and what it held before goes to no thread (an
                    // assignment may leave it in the element taken out,
                    // which the pop destroys).
                    destinations.push_back({a, site, static_cast<unsigned>(i), false});
                    if (!ring) s.storeRange(a, elementsNode, 0);
                    continue;
                }
                const bool byRef = query->elementType && pt && pt.getPointee() == query->elementType;
                // A ring's own address is no element: those are in its cells.
                if (!query->elementType || (!byRef && !ring)) s.copy(a, elementsNode);
                if (!query->elementType || byRef) {
                    s.loadRange(a, elementsNode, 0);
                    s.storeRange(a, elementsNode, 0);
                }
            }
            for (Node r : results) s.copy(elementsNode, r);
            return;
        }
    }
    if (topologyQuery && g.getBody().empty() && !programs(g)) {
        // The runtime's calls of the system with addresses of its own: a
        // futex word, on which it sleeps and wakes, and the calling thread's
        // hazard record, which it alone reads back and its own function
        // takes when the thread exits. None hands them to code that could
        // use a queue.
        static const llvm::StringSet<> system = {"syscall", "pthread_setspecific", "pthread_key_create",
                                                 "pthread_atfork"};
        if (f && runtimeFiles.contains(f) && system.contains(g.getSymName())) return;
        // The lifted C queue's functions, compiled apart (shim/c_queue.cpp),
        // and a constructor only declared, in IR written by hand.
        if (!args.empty() && (isCQueueRuntime(g) || getSemanticKind(g) == SemanticOpKind::QueueConstruction))
            return queueOperation(args, results);
    }
    llvm::SmallVector<Node, 4> passed(args.begin(), args.end());
    if (topologyQuery && !g.getBody().empty()) {
        standIns(g, passed);
        args = passed;
    }
    if (!g.getBody().empty()) {
        // A constructor's complete object: one not handed a base subobject
        // (cir.base_class_addr) of another object under construction.
        if (cxx && g.isCxxConstructor())
            if (std::optional<unsigned> self = thisArg(g); self && *self < args.size())
                if (auto c = dyn_cast_or_null<cir::CIRCallOpInterface>(site);
                    c && *self < c.getNumArgOperands() &&
                    !c.getArgOperand(*self).getDefiningOp<cir::BaseClassAddrOp>()) {
                    Operation *ctor = g;
                    s.onLocation(args[*self], [this, ctor](Loc l) {
                        if (l == s.anything || isMade(l)) return;
                        auto &v = completeAt[s.objectOf(l)];
                        if (!llvm::is_contained(v, ctor)) v.push_back(ctor);
                    });
                }
        link(g, args, results);
        // A function a linked file defines too (a weak or inline one): the
        // link may bind the call to that file's copy.
        if (replacedElsewhere(g))
            unknown(args, results, where(f),
                    where(g) + (world && world->openWorld() ? ", which another file of the program may define too"
                                                            : ", which a file linked with this one defines too"));
        return;
    }
    library(g, args, results, site, f);
}

void PointsTo::Builder::callSymbol(StringRef sym, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results,
                                   Operation *site, cir::FuncOp f) {
    cir::FuncOp g = throughAliases(module, symbolIn<cir::FuncOp>(module, sym));
    if (!g) return unknown(args, results, where(f), "a function the pass cannot find");
    callFunction(g, args, results, site, f);
}

Object PointsTo::Builder::heapSite(Operation *site, cir::FuncOp f) {
    auto [it, fresh] = heaps.try_emplace(site, 0);
    if (fresh) {
        // Typed by what the program builds in it: the one pointer type its
        // result is cast to; storage cast to several types, or to none, has
        // no layout.
        Type t;
        bool several = false;
        for (Value r : site->getResults())
            for (Operation *u : r.getUsers())
                if (auto cs = dyn_cast<cir::CastOp>(u))
                    if (auto p = dyn_cast<cir::PointerType>(cs.getResult().getType());
                        p && !isa<cir::VoidType>(p.getPointee())) {
                        several |= t && t != p.getPointee();
                        t = p.getPointee();
                    }
        // A result typed as what it allocates (cir.alloc.exception's).
        if (!t && site->getNumResults() == 1)
            if (auto p = dyn_cast<cir::PointerType>(site->getResult(0).getType()); p && !isa<cir::VoidType>(p.getPointee()))
                t = p.getPointee();
        const std::string name = "heap@" + (f ? pretty(f.getSymName()) : std::string("init")) + "#" +
                                 std::to_string(heapsIn[f]++);
        it->second = several || !t ? s.addOpaqueObject(name) : heapObject(t, name);
        printed.push_back(it->second);
    }
    return it->second;
}

void PointsTo::Builder::recordStarts(Type t, Type want, uint64_t base, std::vector<uint64_t> &out,
                                      unsigned depth) {
    if (depth > 32) return;
    if (auto a = dyn_cast<cir::ArrayType>(t)) return recordStarts(a.getElementType(), want, base, out, depth + 1);
    auto r = dyn_cast<cir::RecordType>(t);
    if (!r || r.isIncomplete()) return;
    if (!want || Type(r) == want) out.push_back(base);
    for (unsigned i = 0; i < r.getNumElements(); ++i)
        recordStarts(r.getElementType(i), want, base + memberOffset(r, i), out, depth + 1);
}

void PointsTo::Builder::dynamicCast(Node src, Node dst, Type want) {
    if (!want || !isa<cir::RecordType>(want)) want = Type();  // void: a most derived object, of any type
    s.onLocation(src, [this, dst, want](Loc l) {
        if (l == s.anything || isMade(l) || l == abi) return s.addressOf(dst, l);
        const Object o = s.objectOf(l);
        auto t = types.find(o);
        if (t == types.end() || s.isCollapsed(o)) return s.addressOf(dst, s.firstLocation(o));
        // Each subobject of the type cast to; where the object's layout has
        // none (an object built in storage of another type), the source's
        // own location and the start of every record subobject. An object
        // built in an array of bytes is any byte a step along it reaches.
        std::vector<uint64_t> starts;
        recordStarts(t->second, want, 0, starts);
        if (starts.empty()) {
            s.addressOf(dst, l);
            recordStarts(t->second, Type(), 0, starts);
        }
        for (uint64_t off : starts)
            if (Loc x = s.location(o, int64_t(off)); x != kNone) s.addressOf(dst, x);
        const Node at = s.addNode();
        s.addressOf(at, l);
        s.stride(at, dst, false);
    });
}

void PointsTo::Builder::library(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results,
                                Operation *site, cir::FuncOp f) {
    const StringRef sym = g.getSymName();
    const std::string name = pretty(sym);
    if (site) visiting = site;
    if (programs(g)) return unknown(args, results, where(f), name + ", which has no body here");
    // The Itanium ABI's __dynamic_cast(src, src_type, dst_type, hint): a
    // pointer to a subobject of the object src is in, or null; it keeps
    // nothing.
    if (sym == "__dynamic_cast" && !args.empty()) {
        // Cast to the type its result is cast to.
        Type want;
        if (site)
            for (Value r : site->getResults())
                for (Operation *u : r.getUsers())
                    if (auto cs = dyn_cast<cir::CastOp>(u))
                        if (auto p = dyn_cast<cir::PointerType>(cs.getResult().getType())) want = p.getPointee();
        for (Node r : results) dynamicCast(args[0], r, want);
        return;
    }
    const LibModel m = libraryModel(g);
    auto c = dyn_cast_or_null<cir::CIRCallOpInterface>(site);
    auto constArg = [&](unsigned i) -> uint64_t {
        if (!c || i >= c.getNumArgOperands()) return 0;
        Value v = c.getArgOperand(i);
        while (auto cs = v.getDefiningOp<cir::CastOp>()) v = cs.getSrc();
        if (auto k = v.getDefiningOp<cir::ConstantOp>())
            if (auto ia = dyn_cast<cir::IntAttr>(k.getValue())) return ia.getUInt();
        return 0;
    };
    auto conv = [&](unsigned fmtArg) {
        return c && fmtArg < c.getNumArgOperands() ? conversions(c.getArgOperand(fmtArg)) : std::nullopt;
    };
    // A pointer to any byte of what `p` points to.
    auto anyByte = [&](Node p) {
        const Node at = s.addNode();
        s.copy(p, at);
        s.stride(p, at, true, false);
        return at;
    };
    switch (m.kind) {
    case Lib::Fresh: {
        const Object o = heapSite(site, f);
        // posix_memalign stores the block through its first argument.
        if (sym == "posix_memalign") {
            if (!args.empty()) {
                const Node block = s.addNode();
                s.addressOf(block, s.firstLocation(o));
                s.store(args[0], block);
            }
            return;
        }
        for (Node r : results) s.addressOf(r, s.firstLocation(o));
        // Storage the library hands out as its own (a FILE, an environment
        // string, a table of its locale) is its too: the outside names it,
        // and may have written into it.
        if (!isAllocator(g) && sym != "__cxa_allocate_exception")
            root(o, where(f) + " takes storage " + name + " keeps as its own, which may hold it");
        return;
    }
    case Lib::Inert:
        return;
    case Lib::FirstArg:
        if (args.empty()) return;
        // realloc returns its argument's storage or fresh storage that holds
        // what it held (all of it, its argument being null).
        if (sym == "realloc") {
            const Object o = heapSite(site, f);
            for (Node r : results) {
                s.copy(args[0], r);
                s.addressOf(r, s.firstLocation(o));
                s.copyBytes(r, args[0], 0);
            }
            return;
        }
        // memchr, strchr, strrchr, strstr and strpbrk find a byte of their
        // first argument, any one; memset returns its argument.
        if (sym.contains("memset")) {
            for (Node r : results) s.copy(args[0], r);
            return;
        }
        for (Node r : results) s.copy(anyByte(args[0]), r);
        return;
    case Lib::Copy:
        if (sym == "strdup" || sym == "strndup") {
            const Object o = heapSite(site, f);
            for (Node r : results) {
                s.addressOf(r, s.firstLocation(o));
                if (!args.empty()) s.copyBytes(r, args[0], 0);
            }
            return;
        }
        if (query && c && sym.contains("mem") && c.getNumArgOperands() >= 2)
            copies.push_back({c.getArgOperand(0), c.getArgOperand(1), f, site});
        if (args.size() >= 2) {
            // strcat and strncat copy to the destination's end, any byte of
            // it; stpcpy returns its end.
            const bool atEnd = sym.contains("strcat") || sym.contains("strncat");
            s.copyBytes(atEnd ? anyByte(args[0]) : args[0], args[1], sym.contains("mem") ? constArg(2) : 0);
        }
        if (!args.empty())
            for (Node r : results) s.copy(sym.contains("stpcpy") ? anyByte(args[0]) : args[0], r);
        return;
    case Lib::EndPtr:
        if (args.size() >= 2) {
            // A pointer into the string, at any byte of it.
            const Node end = s.addNode();
            s.copy(args[0], end);
            s.stride(args[0], end, true, false);
            s.store(args[1], end);
        }
        [[fallthrough]];
    case Lib::FromString:
        if (!args.empty())
            for (Node r : results) s.loadRange(args[0], r, 0);
        return;
    case Lib::PutValue:
        if (m.arg < args.size()) s.copy(args[m.arg], handed(where(f) + " writes a value that may point to it with " + name));
        return;
    case Lib::Insert:
        // The stream, then what it writes: the value and its memory.
        if (args.size() >= 2) {
            const Node to = handed(where(f) + " writes a value that may point to it with " + name);
            s.copy(args[1], to);
            s.loadRange(args[1], to, 0);
        }
        if (!args.empty())
            for (Node r : results) s.copy(args[0], r);
        return;
    case Lib::Structure: {
        // Links its arguments' memory into each other, at this call only: of
        // a tree's or a list's node the links alone, not the value after
        // them.
        const Node linkedHere = s.addNode();
        auto links = [&](unsigned i) -> uint64_t {
            auto c = dyn_cast_or_null<cir::CIRCallOpInterface>(site);
            auto p = topologyQuery && c && i < c.getNumArgOperands()
                         ? dyn_cast<cir::PointerType>(c.getArgOperand(i).getType())
                         : cir::PointerType();
            auto r = p ? dyn_cast<cir::RecordType>(p.getPointee()) : cir::RecordType();
            return r && !r.isIncomplete() && recordName(r).ends_with("_node_base") ? sizeOf(r) : 0;
        };
        for (auto [i, a] : llvm::enumerate(args)) {
            s.copy(a, linkedHere);
            s.loadRange(a, linkedHere, links(i));
        }
        for (auto [i, a] : llvm::enumerate(args)) s.storeRange(a, linkedHere, links(i));
        for (Node r : results) s.copy(linkedHere, r);
        return;
    }
    case Lib::Print: {
        if (sym == "vprintf") {
            // A va_list: the values, and the memory they point to.
            if (args.size() >= 2) {
                const Node values = s.addNode();
                s.loadRange(args[1], values, 0);
                const Node to = printedTo(f, name);
                s.copy(values, to);
                s.loadRange(values, to, 0);
            }
            return;
        }
        auto cv = conv(m.arg);
        for (unsigned i = m.arg + 1, k = 0; i < args.size(); ++i, ++k) {
            const char what = cv && k < cv->size() ? (*cv)[k] : 'x';
            const Node to = printedTo(f, name);
            if (what == 's' || what == 'x') s.loadRange(args[i], to, 0);
            if (what == 'v' || what == 'x') s.copy(args[i], to);
        }
        return;
    }
    case Lib::PrintTo: {
        if (args.empty()) return;
        auto cv = conv(m.arg);
        const Node into = s.addNode();
        s.storeRange(args[0], into, 0);
        for (unsigned i = m.arg + 1, k = 0; i < args.size(); ++i, ++k) {
            const char what = cv && k < cv->size() ? (*cv)[k] : 'x';
            if (what == 's' || what == 'x') s.loadRange(args[i], into, 0);
            if (what == 'v' || what == 'x') s.copy(args[i], into);
        }
        return;
    }
    case Lib::Scan:
        for (unsigned i = m.arg + 1; i < args.size(); ++i) s.storeRange(args[i], madeValues(), 0);
        return;
    case Lib::ScanFrom: {
        if (args.empty()) return;
        const Node from = s.addNode();
        s.loadRange(args[0], from, 0);
        for (unsigned i = m.arg + 1; i < args.size(); ++i) s.storeRange(args[i], from, 0);
        return;
    }
    case Lib::WriteOut: {
        const uint64_t len = sym == "fwrite" ? constArg(1) * constArg(2) : sym == "write" ? constArg(2) : 0;
        if (m.arg < args.size())
            s.loadRange(args[m.arg], handed(where(f) + " writes memory that may hold it with " + name), len);
        return;
    }
    case Lib::ReadIn:
        if (m.arg < args.size()) s.storeRange(args[m.arg], madeValues(), 0);
        if (sym == "fgets" && !args.empty())
            for (Node r : results) s.copy(args[0], r);
        return;
    case Lib::ThreadJoin:
        if (args.size() >= 2) s.store(args[1], threads());
        return;
    case Lib::ThreadExit:
        if (!args.empty()) s.copy(args[0], threads());
        return;
    case Lib::Callback: {
        if (m.fn >= args.size()) break;
        // Called later with the argument as parameter `param`, after
        // values of the library's own.
        llvm::SmallVector<Node, 2> cbArgs;
        for (unsigned i = 0; i < m.param; ++i) cbArgs.push_back(madeValues());
        if (m.hasArg && m.arg < args.size()) {
            cbArgs.push_back(args[m.arg]);
            if (query) startedWith.push_back(args[m.arg]);
        }
        llvm::SmallVector<Node, 1> cbResults;
        if (sym == "pthread_create") cbResults.push_back(threads());
        s.onLocation(args[m.fn], [this, site, f, cbArgs, cbResults](Loc l) {
            visiting = site;
            auto it = l == s.anything || isMade(l) || l == abi ? functionOf.end() : functionOf.find(s.objectOf(l));
            if (it == functionOf.end()) {
                // A function the pass does not see; data calls nothing.
                if (l == s.anything || isMade(l) || l == abi)
                    unknown(cbArgs, cbResults, where(f), "a callback that may be code the pass does not see");
                return;
            }
            auto fn = cast<cir::FuncOp>(it->second);
            if (!linked.insert({site, fn}).second) return;
            if (isRuntime(fn)) return runtimeCall(cbArgs, cbResults);
            if (fn.getBody().empty())
                return unknown(cbArgs, cbResults, where(f), where(fn) + ", a callback with no body here");
            link(fn, cbArgs, cbResults);
        });
        return;
    }
    case Lib::ThreadStart: {
        if (args.size() < 2) break;
        // std::thread's state, run by its _M_run.
        bool any = false;
        const Node state = s.addNode();
        s.loadRange(args[1], state, 0);
        if (query) startedWith.push_back(state);
        for (cir::FuncOp run : module.getOps<cir::FuncOp>()) {
            if (run.getBody().empty() || run.getNumArguments() == 0) continue;
            Name n = nameOf(run.getSymName());
            if (n.base != "_M_run" || !StringRef(n.context).starts_with("std::thread::_State_impl<")) continue;
            // Its own states, by their vtable: every closure a thread is
            // started with would be one with all the others.
            link(run, {topologyQuery ? receiversOf(run, state) : state}, {});
            any = true;
        }
        if (any) return;
        break;
    }
    case Lib::Unknown:
        break;
    }
    unknown(args, results, where(f), name + ", which has no body here", site);
}

void PointsTo::Builder::call(cir::CIRCallOpInterface c, cir::FuncOp f) {
    llvm::SmallVector<Node, 4> args, results;
    for (unsigned i = 0; i < c.getNumArgOperands(); ++i) args.push_back(node(c.getArgOperand(i)));
    for (Value r : c->getResults()) results.push_back(node(r));
    if (c.isIndirect()) {
        Operation *op = c;
        const Node callee = node(c.getIndirectCall());
        // A virtual call reads its callee from a slot of the vtable the
        // object's vptr holds.
        Node vptr = kNone;
        if (auto ld = c.getIndirectCall().getDefiningOp<cir::LoadOp>())
            if (auto vf = ld.getAddr().getDefiningOp<cir::VTableGetVirtualFnAddrOp>())
                if (auto ld2 = vf.getVptr().getDefiningOp<cir::LoadOp>()) vptr = node(ld2.getAddr());
        s.onLocation(callee, [this, op, f, vptr, args, results](Loc l) {
            visiting = op;
            if (l == s.anything || isMade(l)) {
                // A function of the outside's, or any.
                if (l == s.anything)
                    for (Node r : results) s.addressOf(r, s.anything);
                if (unknownSites.insert(op).second)
                    unknown(args, results, where(f), "an indirect call that may reach code the pass does not see");
                return;
            }
            if (l == abi) {
                // Decided once the sets are known (build): a function of the
                // module's the call may reach too is the one it reaches.
                if (abiCallSites.insert(op).second) abiCalls.push_back({op, vptr, args, results});
                return;
            }
            // Data the pointer may hold calls nothing a run could reach.
            auto it = functionOf.find(s.objectOf(l));
            if (it == functionOf.end()) return;
            auto fn = cast<cir::FuncOp>(it->second);
            // The topology analysis follows a pointer to a function of another
            // type: calling through it is undefined, and works, and programs
            // do it with callbacks that take a void *.
            if (cxx && !(virtualCall(op) ? virtualMayCall(op, fn) : topologyQuery || pointerMayCall(op, fn))) return;
            if (!linked.insert({op, fn}).second) return;
            if (topologyQuery && virtualCall(op)) return callFunction(fn, receivers(op, fn, args), results, op, f);
            callFunction(fn, args, results, op, f);
        });
        return;
    }
    cir::FuncOp g;
    if (auto cc = dyn_cast<cir::CallOp>(c.getOperation())) g = lookupCallee(cc);
    else if (auto sym = llvm::dyn_cast_if_present<SymbolRefAttr>(c.getCallableForCallee()))
        g = symbolIn<cir::FuncOp>(module, sym.getLeafReference());
    // An alias calls its aliasee, unless the link may replace it.
    g = throughAliases(module, g);
    if (!g) return unknown(args, results, where(f), "a function the pass cannot find");
    callFunction(g, args, results, c, f);
}

bool PointsTo::Builder::sameType(Type a, Type b, unsigned depth) {
    if (a == b || depth > 8) return true;
    auto pa = dyn_cast<cir::PointerType>(a), pb = dyn_cast<cir::PointerType>(b);
    if (pa && pb) return sameType(pa.getPointee(), pb.getPointee(), depth + 1);
    auto ra = dyn_cast<cir::RecordType>(a);
    if (ra && ra.getName()) return sameClass(b, ra);
    auto aa = dyn_cast<cir::ArrayType>(a), ab = dyn_cast<cir::ArrayType>(b);
    if (aa && ab) return aa.getSize() == ab.getSize() && sameType(aa.getElementType(), ab.getElementType(), depth + 1);
    auto fa = dyn_cast<cir::FuncType>(a), fb = dyn_cast<cir::FuncType>(b);
    if (fa && fb) {
        if (fa.getInputs().size() != fb.getInputs().size()) return false;
        for (auto [x, y] : llvm::zip(fa.getInputs(), fb.getInputs()))
            if (!sameType(x, y, depth + 1)) return false;
        return sameType(fa.getReturnType(), fb.getReturnType(), depth + 1);
    }
    return false;
}

bool PointsTo::Builder::virtualCall(Operation *op) {
    // The callee read from a slot of a vtable.
    auto ld = cast<cir::CIRCallOpInterface>(op).getIndirectCall().getDefiningOp<cir::LoadOp>();
    return ld && ld.getAddr().getDefiningOp<cir::VTableGetVirtualFnAddrOp>();
}

bool PointsTo::Builder::virtualMayCall(Operation *op, cir::FuncOp fn) {
    // A virtual call on an object whose dynamic type is not the call's
    // static class or one derived from it is undefined ([expr.call],
    // [class.virtual]): the callee is a member function of such a class
    // (a thunk's object is its overrider's class), one that may hold the
    // static class as a subobject.
    auto c = cast<cir::CIRCallOpInterface>(op);
    auto pt = dyn_cast<cir::PointerType>(c.getIndirectCall().getType());
    auto ct = pt ? dyn_cast<cir::FuncType>(pt.getPointee()) : cir::FuncType();
    cir::FuncType ft = fn.getFunctionType();
    if (!ct || ct.getInputs().empty() || ft.getInputs().empty()) return true;
    auto pc = dyn_cast<cir::PointerType>(ct.getInputs()[0]), pf = dyn_cast<cir::PointerType>(ft.getInputs()[0]);
    auto rc = pc ? dyn_cast<cir::RecordType>(pc.getPointee()) : cir::RecordType();
    auto rf = pf ? dyn_cast<cir::RecordType>(pf.getPointee()) : cir::RecordType();
    if (!rc || !rf) return true;
    return sameClass(rf, rc) || mayContain(rf, rc, /*storage=*/false);
}

bool PointsTo::Builder::pointerMayCall(Operation *op, cir::FuncOp fn) {
    // A call through a pointer to a function of another type is undefined
    // ([expr.call]): the call reaches a function only if each parameter's
    // type is the pointer's. A call through a pointer to a member function
    // passes the object as `void *` (the Itanium ABI's adjusted `this`), so
    // a first parameter of that type is not compared.
    auto c = cast<cir::CIRCallOpInterface>(op);
    auto pt = dyn_cast<cir::PointerType>(c.getIndirectCall().getType());
    auto ct = pt ? dyn_cast<cir::FuncType>(pt.getPointee()) : cir::FuncType();
    if (!ct) return true;
    cir::FuncType ft = fn.getFunctionType();
    if (ct.isVarArg() || ft.isVarArg()) return true;
    if (ct.getInputs().size() != ft.getInputs().size()) return false;
    auto p0 = ct.getInputs().empty() ? cir::PointerType() : dyn_cast<cir::PointerType>(ct.getInputs()[0]);
    const unsigned first = p0 && isa<cir::VoidType>(p0.getPointee()) ? 1 : 0;
    for (unsigned i = first; i < ct.getInputs().size(); ++i)
        if (!sameType(ct.getInputs()[i], ft.getInputs()[i])) return false;
    return true;
}

bool PointsTo::Builder::closureNumber(StringRef mangled) {
    // clang's name for a closure type of a function of internal linkage,
    // "$_<n>" as a source name ("3$_0"), which the demangler does not read.
    for (size_t i = mangled.find("$_"); i != StringRef::npos; i = mangled.find("$_", i + 1))
        if (i > 0 && llvm::isDigit(mangled[i - 1]) && i + 2 < mangled.size() && llvm::isDigit(mangled[i + 2]))
            return true;
    return false;
}

bool PointsTo::Builder::moduleOnlyClass(StringRef name) {
    // A name the demangler gives a closure type or an unnamed class
    // ("'lambda'()", "'unnamed'"), an anonymous namespace, or a scope inside a
    // function ("f()::L"), at any depth of template arguments. A decltype in
    // the name may hold a call followed by "::", so it is not taken for a
    // scope.
    if (name.contains("decltype")) return false;
    return name.contains("'lambda") || name.contains("'unnamed") ||
           name.contains("(anonymous namespace)") || name.contains(")::");
}

bool PointsTo::Builder::abiRead(cir::LoadOp ld) {
    // A function pointer read is a slot of a vtable when it is one (a
    // virtual call, or a pointer to a virtual member function, whose slot
    // ClangIR reads by a byte offset from the vptr).
    if (auto p = dyn_cast<cir::PointerType>(ld.getType()); p && isa<cir::FuncType>(p.getPointee())) return true;
    // Otherwise a read at an address made from a vptr: a slot, the
    // type_info (typeid), offset-to-top (dynamic_cast to void *) or a
    // virtual base's offset (a conversion to it). An address whose origin
    // is not followed (a block's argument, a select, a conditional's
    // result, a chain too long) may be one of these, and is taken for one.
    Value v = ld.getAddr();
    for (unsigned hop = 0; v; ++hop) {
        if (hop >= 16) return true;
        Operation *d = v.getDefiningOp();
        if (!d) return true;
        if (isa<cir::SelectOp, cir::TernaryOp>(d)) return true;
        if (isa<cir::VTableGetVirtualFnAddrOp, cir::VTableGetTypeInfoOp>(d)) return true;
        if (auto c = dyn_cast<cir::CastOp>(d)) {
            v = c.getSrc();
            continue;
        }
        if (auto ps = dyn_cast<cir::PtrStrideOp>(d)) {
            v = ps.getBase();
            continue;
        }
        if (auto l = dyn_cast<cir::LoadOp>(d))
            return isa<cir::VPtrType>(l.getType()) || l.getAddr().getDefiningOp<cir::VTableGetVPtrOp>();
        return false;
    }
    return false;
}

bool PointsTo::Builder::reinterprets(Value v, unsigned depth) {
    llvm::SmallPtrSet<Operation *, 8> slots;
    return reinterprets(v, depth, slots);
}

bool PointsTo::Builder::reinterprets(Value v, unsigned depth, llvm::SmallPtrSetImpl<Operation *> &slots) {
    auto opaque = [](Type t) {
        auto i = dyn_cast<cir::IntType>(t);
        return isa<cir::VoidType>(t) || (i && i.getWidth() == 8);
    };
    // Deny by default: a byte pointer counts as made by a reinterpretation
    // unless every way this function made it is one of those below.
    for (unsigned hop = 0; v && hop < 32 && depth < 8; ++hop) {
        Operation *d = v.getDefiningOp();
        if (!d) {
            // A parameter came in; another block's argument (a branch's
            // value) is not followed.
            auto a = cast<BlockArgument>(v);
            return !(a.getOwner()->isEntryBlock() && isa<cir::FuncOp>(a.getOwner()->getParentOp()));
        }
        if (auto cs = dyn_cast<cir::CastOp>(d)) {
            if (cs.getKind() == cir::CastKind::array_to_ptrdecay) return false;  // an array's own elements
            if (cs.getKind() != cir::CastKind::bitcast) return true;
            auto from = dyn_cast<cir::PointerType>(cs.getSrc().getType());
            if (!from) return true;
            if (!opaque(from.getPointee())) return true;
            v = cs.getSrc();
            continue;
        }
        if (auto ps = dyn_cast<cir::PtrStrideOp>(d)) {
            v = ps.getBase();
            continue;
        }
        // A local slot: what any store into it put there.
        if (auto ld = dyn_cast<cir::LoadOp>(d)) {
            auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
            if (!slot) return false;  // memory: it came in
            // A slot already being followed: what it holds is what its other
            // stores put there, moved along (p = p - 1).
            if (!slots.insert(slot).second) return false;
            for (Operation *u : slot->getUsers()) {
                // A slot used otherwise than loaded from or stored into
                // (its address taken, handed to a call) may hold anything;
                // its lifetime markers are no use.
                if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
                auto st = dyn_cast<cir::StoreOp>(u);
                auto l2 = dyn_cast<cir::LoadOp>(u);
                // Handed to a function of the module's that only loads
                // from it and stores into it (a `T *&` parameter): what it
                // stores is followed there.
                if (auto call = dyn_cast<cir::CallOp>(u)) {
                    cir::FuncOp g = lookupCallee(call);
                    if (!g || g.getBody().empty() || depth + 1 >= 8) return true;
                    auto args = call.getArgOperands();
                    if (args.size() != g.getNumArguments()) return true;
                    for (unsigned i = 0; i < args.size(); ++i)
                        if (args[i] == slot.getResult() && !onlyLoadedStored(g.getArgument(i), depth + 1, slots)) return true;
                    continue;
                }
                if (!(st && st.getAddr() == slot.getResult() && st.getValue() != slot.getResult()) &&
                    !(l2 && l2.getAddr() == slot.getResult()))
                    return true;
                if (st && reinterprets(st.getValue(), depth + 1, slots)) return true;
            }
            return false;
        }
        // A callee's result came in; an address of a member, a global or a
        // local is of its own type.
        if (isa<cir::CIRCallOpInterface, cir::GetMemberOp, cir::GetGlobalOp, cir::AllocaOp>(d)) return false;
        // Either value of a select or a conditional expression.
        if (auto sel = dyn_cast<cir::SelectOp>(d))
            return reinterprets(sel.getTrueValue(), depth + 1, slots) ||
                   reinterprets(sel.getFalseValue(), depth + 1, slots);
        if (d->getNumRegions() > 0) {
            // Structured control flow (cir.ternary): what its yields hand on.
            const unsigned idx = cast<OpResult>(v).getResultNumber();
            bool any = false, made = false;
            d->walk([&](cir::YieldOp y) {
                if (y->getParentOp() != d || idx >= y->getNumOperands()) return;
                any = true;
                made = made || reinterprets(y->getOperand(idx), depth + 1, slots);
            });
            return made || !any;
        }
        return true;  // anything else: as reinterpreted
    }
    return true;  // too deep to tell: as reinterpreted
}

bool PointsTo::Builder::onlyLoadedStored(Value ref, unsigned depth, llvm::SmallPtrSetImpl<Operation *> &slots) {
    if (depth >= 8) return false;
    for (Operation *u : ref.getUsers()) {
        if (auto ld = dyn_cast<cir::LoadOp>(u)) {
            if (ld.getAddr() != ref) return false;
            continue;
        }
        if (auto st = dyn_cast<cir::StoreOp>(u)) {
            if (st.getAddr() == ref && st.getValue() != ref) {
                // What it stores into the slot: not a reinterpretation.
                if (reinterprets(st.getValue(), depth + 1, slots)) return false;
                continue;
            }
            // The address kept in a local slot of its own (a parameter's):
            // each load of it is the address again.
            auto own = st.getAddr().getDefiningOp<cir::AllocaOp>();
            if (st.getValue() != ref || !own) return false;
            for (Operation *w : own->getUsers()) {
                if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(w)) continue;
                if (auto l2 = dyn_cast<cir::LoadOp>(w); l2 && l2.getAddr() == own.getResult()) {
                    if (!onlyLoadedStored(l2.getResult(), depth + 1, slots)) return false;
                    continue;
                }
                // Stores into the slot of its own put other addresses
                // there; each load is then followed as the address anyway.
                if (auto s2 = dyn_cast<cir::StoreOp>(w); s2 && s2.getAddr() == own.getResult() && s2.getValue() != own.getResult())
                    continue;
                return false;
            }
            continue;
        }
        if (auto call = dyn_cast<cir::CallOp>(u)) {
            cir::FuncOp g = lookupCallee(call);
            if (!g || g.getBody().empty()) return false;
            auto args = call.getArgOperands();
            if (args.size() != g.getNumArguments()) return false;
            for (unsigned i = 0; i < args.size(); ++i)
                if (args[i] == ref && !onlyLoadedStored(g.getArgument(i), depth + 1, slots)) return false;
            continue;
        }
        return false;  // anything else: the address may go anywhere
    }
    return true;
}

void PointsTo::Builder::visit(Operation *op, cir::FuncOp f) {
    visiting = op;
    s.setSite(sites.size());
    sites.push_back(op);
    auto N = [&](Value v) { return node(v); };
    auto result = [&]() { return node(op->getResult(0)); };
    auto isRecord = [](Type t) { return isa<cir::RecordType, cir::ArrayType>(t); };

    if (auto a = dyn_cast<cir::AllocaOp>(op)) {
        auto [it, fresh] = allocas.try_emplace(op, 0);
        if (fresh) {
            std::string name = (f ? pretty(f.getSymName()) : std::string("init")) + "." + a.getName().str();
            it->second = typedObject(a.getAllocaType(), name);
            printed.push_back(it->second);
        }
        return s.addressOf(result(), s.firstLocation(it->second));
    }
    if (auto k = dyn_cast<cir::ConstantOp>(op)) {
        Type t = k.getResult().getType();
        if (isRecord(t)) {
            const Node r = temporary(op, t);
            const Object o = temporaries[op];
            flatten(k.getValue(), t, 0, [&](uint64_t off, Loc l) {
                Loc at = s.location(o, int64_t(off));
                if (at == kNone) at = s.firstLocation(o);
                s.addressOf(s.contents(at), l);
            });
            (void)r;
            return;
        }
        const Node r = result();
        flatten(k.getValue(), t, 0, [&](uint64_t, Loc l) { s.addressOf(r, l); });
        return;
    }
    if (auto em = dyn_cast<cir::ExtractMemberOp>(op)) {
        auto r = dyn_cast<cir::RecordType>(em.getRecord().getType());
        const int64_t off = r && !r.isIncomplete() ? int64_t(memberOffset(r, em.getIndex())) : 0;
        const Node member = s.addNode();
        s.field(N(em.getRecord()), member, off);
        // A member that is a record is the address of that part of the
        // temporary; a scalar is what it holds.
        if (isRecord(em.getResult().getType())) return s.copy(member, result());
        return s.load(member, result());
    }
    if (auto im = dyn_cast<cir::InsertMemberOp>(op)) {
        Type t = im.getResult().getType();
        const Node r = temporary(op, t);
        s.copyBytes(r, N(im.getRecord()), sizeOf(t));
        auto rt = dyn_cast<cir::RecordType>(t);
        const Node member = s.addNode();
        s.field(r, member, rt && !rt.isIncomplete() ? int64_t(memberOffset(rt, im.getIndex())) : 0);
        if (isRecord(im.getValue().getType()))
            return s.copyBytes(member, N(im.getValue()), sizeOf(im.getValue().getType()));
        return s.store(member, N(im.getValue()));
    }
    // A distance between two objects is undefined, and names one to whoever
    // has the other; one within an object is a count (addDistances).
    if (isa<cir::PtrDiffOp>(op)) {
        if (topologyQuery) distances.push_back({N(op->getOperand(0)), N(op->getOperand(1)), result()});
        return;
    }
    if (isa<cir::PtrDiffOp>(op)) return;
    if (isa<cir::CmpOp, cir::VecCmpOp, cir::MemSetOp>(op))
        for (Value v : op->getOperands()) decidesBy(v, f);
    if (auto sw = dyn_cast<cir::SwitchOp>(op)) decidesBy(sw.getCondition(), f);
    // Operations that read or write no address through what they are
    // handed, and make none.
    if (isa<cir::CmpOp, cir::LifetimeStartOp, cir::LifetimeEndOp, cir::ConditionOp, cir::MemSetOp, cir::VAEndOp,
            cir::PrefetchOp, cir::ClearCacheOp, cir::ClearPaddingOp, cir::AtomicClearOp,
            cir::AtomicTestAndSetOp, cir::AtomicFenceOp, cir::StackSaveOp, cir::StackRestoreOp, cir::ObjSizeOp,
            cir::IsConstantOp, cir::AssumeOp, cir::EhTypeIdOp, cir::VecCmpOp>(op))
        return;
    // Operations that pass on what their operands hold: a pointer
    // laundered or frozen, a member pointer adjusted, a vector's lanes.
    if (isa<cir::LaunderOp, cir::FreezeOp, cir::ExpectOp, cir::BaseDataMemberOp, cir::DerivedDataMemberOp,
            cir::BaseMethodOp, cir::DerivedMethodOp, cir::ComplexRealPtrOp, cir::ComplexImagPtrOp, cir::VecCreateOp,
            cir::VecInsertOp, cir::VecExtractOp, cir::VecShuffleOp, cir::VecShuffleDynamicOp, cir::VecSplatOp,
            cir::VecTernaryOp, mlir::UnrealizedConversionCastOp>(op)) {
        for (Value r : op->getResults())
            for (Value v : op->getOperands()) s.copy(N(v), N(r));
        return;
    }
    if (auto mc = dyn_cast<cir::MemChrOp>(op)) {
        // Any byte of its argument.
        s.copy(N(mc.getSrc()), result());
        return s.stride(N(mc.getSrc()), result(), true, false);
    }
    if (auto vtt = dyn_cast<cir::VTTAddrPointOp>(op)) {
        // An address point of a VTT: the global's slot, or a step from the
        // VTT pointer a base's constructor is handed.
        const int64_t off = int64_t(vtt.getOffset()) * 8;
        if (vtt.getSymAddr()) return s.field(N(vtt.getSymAddr()), result(), off);
        if (auto name = vtt.getName()) {
            const Object o = globalObject(*name);
            Loc l = s.location(o, off);
            if (l == kNone) {
                s.collapse(o);
                l = s.firstLocation(o);
            }
            return s.addressOf(result(), l);
        }
    }
    if (auto dc = dyn_cast<cir::DynamicCastOp>(op)) {
        auto p = dyn_cast<cir::PointerType>(dc.getResult().getType());
        return dynamicCast(N(dc.getSrc()), result(), p ? p.getPointee() : Type());
    }
    if (auto ti = dyn_cast<cir::VTableGetTypeInfoOp>(op)) return s.field(N(ti.getVptr()), result(), -8);
    if (auto rm = dyn_cast<cir::GetRuntimeMemberOp>(op)) return s.fieldAnywhere(N(rm.getAddr()), result());
    if (auto gm = dyn_cast<cir::GetMethodOp>(op)) {
        // A pointer to member function applied to an object: a function the
        // value names, or, for a virtual one, a slot of the object's vtable
        // past its address point; the object stays the object.
        const Node callee = N(gm.getCallee()), obj = N(gm.getObject());
        s.copy(N(gm.getMethod()), callee);
        if (virtualMethods) {
            const Node vptr = s.addNode();
            s.load(obj, vptr);
            s.loadRange(vptr, callee, 0, /*abi=*/true);
        }
        // The object adjusted to the class of the member function: a base
        // subobject of it, any one.
        dynamicCast(obj, N(gm.getAdjustedThis()), Type());
        return;
    }
    // Exceptions: what is thrown, and what a resumed unwind carries, may
    // be caught by another file's code; what is caught may come from it.
    if (isa<cir::ThrowOp, cir::TryThrowOp>(op)) {
        for (Value v : op->getOperands())
            s.copy(N(v), handed(where(f) + " throws a value that may point to it, and the handler may be another file's"));
        // The runtime destroys the exception with its destructor.
        if (auto d = op->getAttrOfType<FlatSymbolRefAttr>("dtor"))
            exposeFunction(throughAliases(module, symbolIn<cir::FuncOp>(module, d.getValue())));
        return;
    }
    if (isa<cir::ResumeOp, cir::ResumeFlatOp>(op)) {
        for (Value v : op->getOperands())
            s.copy(N(v), handed(where(f) + " resumes an unwind that may carry it, and the handler may be another file's"));
        return;
    }
    if (isa<cir::BeginCatchOp, cir::CatchParamOp, cir::EhInflightOp>(op)) {
        for (Value r : op->getResults())
            s.copy(taken(where(f) + " catches a value that may point to it, which another file's code may throw"), N(r));
        return;
    }
    if (auto ic = dyn_cast<cir::InitCatchParamOp>(op)) {
        // The exception, or a pointer to it, into the handler's parameter.
        s.copyBytes(N(ic.getParamAddr()), N(ic.getExnPtr()), 0);
        return s.store(N(ic.getParamAddr()), N(ic.getExnPtr()));
    }
    if (auto cc = dyn_cast<cir::ConstructCatchParamOp>(op)) {
        s.storeRange(N(cc.getParamAddr()), madeValues(), 0);
        if (auto fn = cc.getCopyFnAttr()) callSymbol(fn.getValue(), {N(cc.getParamAddr()), madeValues()}, {}, op, f);
        return;
    }
    if (isa<cir::AllocExceptionOp>(op)) return s.addressOf(result(), s.firstLocation(heapSite(op, f)));
    if (auto da = dyn_cast<cir::DeleteArrayOp>(op)) {
        // Each element's destructor, then the deallocation function.
        const Node a = N(da.getAddress());
        if (auto d = da.getElementDtorAttr()) callSymbol(d.getValue(), {a}, {}, op, f);
        callSymbol(da.getDeleteFnAttr().getValue(), {a}, {}, op, f);
        return;
    }
    if (auto gg = dyn_cast<cir::GetGlobalOp>(op)) return s.addressOf(result(), symbolLocation(gg.getName(), ArrayAttr()));
    if (auto vt = dyn_cast<cir::VTableAddrPointOp>(op)) {
        const Object o = globalObject(vt.getName());
        auto g = symbolIn<cir::GlobalOp>(module, vt.getName());
        auto r = g ? dyn_cast<cir::RecordType>(g.getSymType()) : cir::RecordType();
        auto ap = vt.getAddressPoint();
        int64_t off = int64_t(ap.getOffset()) * 8;
        if (r && !r.isIncomplete() && unsigned(ap.getIndex()) < r.getNumElements()) off += memberOffset(r, ap.getIndex());
        Loc l = s.location(o, off);
        if (l == kNone) l = s.firstLocation(o);
        return s.addressOf(result(), l);
    }
    if (auto c = dyn_cast<cir::CastOp>(op)) {
        if (query && isa<cir::PointerType>(c.getResult().getType())) casts.push_back({c, f});
        switch (c.getKind()) {
        case cir::CastKind::ptr_to_bool:
        case cir::CastKind::int_to_bool:
        case cir::CastKind::float_to_bool:
            decidesBy(c.getSrc(), f);
            return;
        case cir::CastKind::int_to_ptr:
            // Any byte of what the integer was made from, and, since an
            // integer may also hold a value the sets do not follow (one
            // parsed from text, mixed with a known address by a select or
            // by arithmetic), any byte of any object whose address the
            // module converts to an integer.
            // The runtime's integers hold its own tagged pointers and nothing
            // else.
            ++intToPtr;
            if (!topologyQuery || !(f && runtimeFiles.contains(f))) s.fieldAnywhere(exposedNode(), result());
            return s.fieldAnywhere(N(c.getSrc()), result());
        case cir::CastKind::ptr_to_int:
            if (topologyQuery && programCode(f)) {
                if (programExposed == kNone) programExposed = s.addNode();
                s.copy(N(c.getSrc()), programExposed);
            }
            s.copy(N(c.getSrc()), exposedNode());
            return s.copy(N(c.getSrc()), result());
        default:
            // A pointer converted to a pointer to a class from one to another
            // type may be where an object of the class was made: a placement
            // new-expression is such a conversion (storage reused,
            // [basic.life]), and so is storage malloc returns, which the
            // analysis cannot tell from a static_cast.
            if (cxx && c.getKind() == cir::CastKind::bitcast)
                if (auto to = dyn_cast<cir::PointerType>(c.getResult().getType())) {
                    // A union, or an array, makes what it holds as a class does.
                    Type made = to.getPointee(), one = made;
                    while (auto a = dyn_cast<cir::ArrayType>(one)) one = a.getElementType();
                    if (auto rec = dyn_cast<cir::RecordType>(one); rec && !rec.isIncomplete() && s.settings().typeFilters) {
                        auto from = dyn_cast<cir::PointerType>(c.getSrc().getType());
                        if (!from || (one == made ? !sameClass(from.getPointee(), rec) : from.getPointee() != made))
                            constructs(N(c.getSrc()), made, /*conversion=*/true);
                    }
                }
            return s.copy(N(c.getSrc()), result());
        }
    }
    if (auto ld = dyn_cast<cir::LoadOp>(op)) {
        if (isRecord(ld.getType()))
            return s.copyBytes(temporary(op, ld.getType()), N(ld.getAddr()), sizeOf(ld.getType()));
        loadScalar(N(ld.getAddr()), ld.getResult(), abiRead(ld));
        return;
    }
    if (auto st = dyn_cast<cir::StoreOp>(op)) {
        if (isRecord(st.getValue().getType()))
            return s.copyBytes(N(st.getAddr()), N(st.getValue()), sizeOf(st.getValue().getType()));
        return storeScalar(N(st.getAddr()), st.getValue());
    }
    if (auto cp = dyn_cast<cir::CopyOp>(op))
        return s.copyBytes(N(cp.getDst()), N(cp.getSrc()), sizeOf(cp.getDst().getType().getPointee()));
    if (isa<cir::MemCpyOp, cir::MemMoveOp>(op) && op->getNumOperands() >= 2) {
        if (query) copies.push_back({op->getOperand(0), op->getOperand(1), f, op});
        uint64_t len = 0;
        if (op->getNumOperands() >= 3)
            if (auto k = op->getOperand(2).getDefiningOp<cir::ConstantOp>())
                if (auto ia = dyn_cast<cir::IntAttr>(k.getValue())) len = ia.getUInt();
        return s.copyBytes(N(op->getOperand(0)), N(op->getOperand(1)), len);
    }
    if (auto gm = dyn_cast<cir::GetMemberOp>(op)) {
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto r = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (query && r && r.isUnion()) unionSteps.push_back({gm, f});
        if (!r || r.isIncomplete()) return s.fieldAnywhere(N(gm.getAddr()), result());
        Node base = N(gm.getAddr());
        // A member of a class is reached only on an object of it. A member
        // function's own object is filtered already, where it is linked.
        if (cxx && filtered(r) && !ownObject(gm.getAddr(), f, r)) {
            base = s.addNode();
            filter(N(gm.getAddr()), base, r);
        }
        return s.field(base, result(), int64_t(memberOffset(r, gm.getIndex())));
    }
    if (auto ps = dyn_cast<cir::PtrStrideOp>(op)) {
        decidesBy(ps.getStride(), f);
        auto pt = dyn_cast<cir::PointerType>(ps.getBase().getType());
        Type e = pt ? pt.getPointee() : Type();
        auto i = dyn_cast_or_null<cir::IntType>(e);
        // A typed pointer stays at its element (the elements are one); a
        // byte pointer may reach any byte of the object.
        const bool bytes = !e || isa<cir::VoidType>(e) || (i && i.getWidth() == 8);
        if (!bytes) s.copy(N(ps.getBase()), result());
        // A byte pointer the module made from a pointer to another type
        // reinterprets the object, and collapses it; one handed in (a
        // parameter, a load of memory) walks it.
        return s.stride(N(ps.getBase()), result(), bytes, bytes && reinterprets(ps.getBase()));
    }
    if (auto ge = dyn_cast<cir::GetElementOp>(op)) {
        decidesBy(ge.getIndex(), f);
        s.copy(N(ge.getBase()), result());
        return s.stride(N(ge.getBase()), result(), false);
    }
    if (auto b = dyn_cast<cir::BaseClassAddrOp>(op))
        return s.field(N(b.getDerivedAddr()), result(), int64_t(b.getOffset().getZExtValue()));
    if (auto d = dyn_cast<cir::DerivedClassAddrOp>(op))
        return s.field(N(d.getBaseAddr()), result(), -int64_t(d.getOffset().getZExtValue()));
    if (auto vp = dyn_cast<cir::VTableGetVPtrOp>(op)) return s.copy(N(vp.getSrc()), result());
    if (auto vf = dyn_cast<cir::VTableGetVirtualFnAddrOp>(op)) {
        // The slot is read only from a vtable an object of the call's class
        // may hold (docs/lifting.md, "A call reaches only a function of its
        // type"): other known objects in the vptr's set are left out.
        const int64_t slot = int64_t(vf.getIndex());
        cir::RecordType c;
        if (auto p1 = dyn_cast<cir::PointerType>(vf.getType()))
            if (auto p2 = dyn_cast<cir::PointerType>(p1.getPointee()))
                if (auto ft = dyn_cast<cir::FuncType>(p2.getPointee()); ft && !ft.getInputs().empty())
                    if (auto pt = dyn_cast<cir::PointerType>(ft.getInputs()[0]))
                        c = dyn_cast<cir::RecordType>(pt.getPointee());
        if (!cxx || !c) return s.field(N(vf.getVptr()), result(), slot * 8);
        const unsigned kind = nextClass++;
        vptrKinds[kind] = {c, uint64_t(slot)};
        const Node vptrs = s.addNode();
        s.filter(N(vf.getVptr()), vptrs, kind);
        return s.field(vptrs, result(), slot * 8);
    }
    if (isa<cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicCmpXchgOp>(op) && op->getNumOperands() > 0) {
        const Node p = N(op->getOperand(0));
        for (Value v : op->getOperands().drop_front()) storeScalar(p, v);
        for (Value v : op->getResults()) loadScalar(p, v);
        // An arithmetic or bitwise update of a pointer in memory (a bump
        // pointer's fetch_add) moves it as a byte pointer's stride does.
        if (isa<cir::AtomicFetchOp>(op)) {
            const Node old = s.addNode(), moved = s.addNode();
            s.load(p, old);
            s.stride(old, moved, true, false);
            s.store(p, moved);
        }
        return;
    }
    if (isa<cir::SetBitfieldOp>(op) && op->getNumOperands() >= 2) {
        s.store(N(op->getOperand(0)), N(op->getOperand(1)));
        for (Value v : op->getResults()) s.copy(N(op->getOperand(1)), N(v));
        return;
    }
    if (isa<cir::GetBitfieldOp>(op) && op->getNumOperands() >= 1) {
        for (Value v : op->getResults()) s.load(N(op->getOperand(0)), N(v));
        return;
    }
    // A va_list holds the variadic arguments of the function that started
    // it, wherever it is handed.
    if (isa<cir::VAStartOp>(op) && op->getNumOperands() > 0) {
        if (f) s.storeRange(N(op->getOperand(0)), vararg(f), 0);
        return;
    }
    if (isa<cir::VACopyOp>(op) && op->getNumOperands() >= 2)
        return s.copyBytes(N(op->getOperand(0)), N(op->getOperand(1)), 0);
    if (isa<cir::VAArgOp>(op)) {
        for (Value v : op->getResults()) {
            if (op->getNumOperands() > 0) s.loadRange(N(op->getOperand(0)), N(v), 0);
            if (f) s.copy(vararg(f), N(v));
        }
        return;
    }
    if (auto r = dyn_cast<cir::ReturnOp>(op)) {
        for (Value v : r.getOperands()) s.copy(N(v), ret(f));
        return;
    }
    if (auto y = dyn_cast<cir::YieldOp>(op)) {
        Operation *parent = op->getParentOp();
        if (parent && parent->getNumResults() == y->getNumOperands())
            for (auto [a, b] : llvm::zip(y->getOperands(), parent->getResults())) s.copy(N(a), N(b));
        return;
    }
    if (auto c = dyn_cast<cir::CIRCallOpInterface>(op)) return call(c, f);
    if (auto br = dyn_cast<BranchOpInterface>(op)) {
        for (unsigned i = 0; i < op->getNumSuccessors(); ++i) {
            OperandRange ops = br.getSuccessorOperands(i).getForwardedOperands();
            for (auto [a, b] : llvm::zip(ops, op->getSuccessor(i)->getArguments())) s.copy(N(a), N(b));
        }
        return;
    }
    if (isa<WTCDialect>(op->getDialect())) return dialectOp(op, f);
    // Inline assembly does what it likes with its operands and the
    // memory they reach.
    if (isa<cir::InlineAsmOp>(op)) {
        for (Value v : op->getOperands()) s.copy(N(v), handed(where(f) + " hands a value that may point to it to inline assembly"));
        for (Value v : op->getResults())
            s.copy(taken(where(f) + " takes a value that may point to it from inline assembly"), N(v));
        return;
    }
    if (auto sel = dyn_cast<cir::SelectOp>(op)) {
        s.copy(N(sel.getTrueValue()), result());
        s.copy(N(sel.getFalseValue()), result());
        return;
    }
    // Anything else: its results may carry what its operands do. One that
    // takes or makes an address is not modelled, and is the outside's: what
    // it is handed is named, what it makes is the outside's (no silent
    // fallback). Structured control flow hands its values on by its
    // yields.
    auto addressLike = [](Type t) { return isa<cir::PointerType, cir::RecordType, cir::ArrayType, cir::MethodType>(t); };
    const bool takes = llvm::any_of(op->getOperandTypes(), addressLike);
    bool makes = llvm::any_of(op->getResultTypes(), addressLike);
    // The arguments of its regions' blocks come from it: what it is handed,
    // and, for an address, what the outside makes. Its results come from
    // its yields.
    if (op->getNumRegions() > 0) {
        makes = false;
        for (Region &r : op->getRegions())
            for (Block &b : r)
                for (BlockArgument a : b.getArguments()) {
                    for (Value v : op->getOperands()) s.copy(N(v), N(a));
                    if (addressLike(a.getType())) {
                        s.copy(taken(where(f) + " takes a value that may point to it from " +
                                     op->getName().getStringRef().str() + ", which the analysis does not model"),
                               N(a));
                        makes = true;
                    }
                }
        if (!takes && !makes) return;
        ++unmodelled[op->getName().getStringRef().str()];
        for (Value v : op->getOperands())
            if (addressLike(v.getType()))
                s.copy(N(v), handed(where(f) + " hands a value that may point to it to " +
                                    op->getName().getStringRef().str() + ", which the analysis does not model"));
        return;
    }
    for (Value r : op->getResults())
        for (Value v : op->getOperands()) s.copy(N(v), N(r));
    if (!takes && !makes) return;
    ++unmodelled[op->getName().getStringRef().str()];
    const std::string opName = op->getName().getStringRef().str();
    for (Value v : op->getOperands())
        if (addressLike(v.getType()))
            s.copy(N(v), handed(where(f) + " hands a value that may point to it to " + opName +
                                ", which the analysis does not model"));
    for (Value r : op->getResults())
        s.copy(taken(where(f) + " takes a value that may point to it from " + opName +
                     ", which the analysis does not model"),
               N(r));
}

bool PointsTo::Builder::stdoutMoved() {
    if (stdoutMoves) return *stdoutMoves;
    bool moved = false;
    for (StringRef n : {"stdout", "freopen", "freopen64", "dup2", "dup3"})
        moved |= (world && world->names(n)) || SymbolTable::lookupSymbolIn(module, n);
    return *(stdoutMoves = moved);
}

void PointsTo::Builder::dialectOp(Operation *op, cir::FuncOp f) {
    llvm::SmallVector<Node, 4> args, results;
    for (Value v : op->getOperands()) args.push_back(node(v));
    for (Value r : op->getResults()) results.push_back(node(r));
    // A call of the function it was lifted from, its operands in the order
    // that takes them: a pop that returns through a slot takes the slot
    // first (LowerWTCToCIR.cpp).
    auto impl = op->getAttrOfType<FlatSymbolRefAttr>("fallback_impl");
    if (cir::FuncOp g = impl ? symbolIn<cir::FuncOp>(module, impl.getValue()) : cir::FuncOp();
        g && !g.getBody().empty()) {
        auto pop = dyn_cast<QueuePopOp>(op);
        if (pop && !pop.getArgs().empty() && !pop.getTransfer()) std::swap(args[0], args[1]);
        return callFunction(g, args, results, op, f);
    }
    if (!isa<QueuePushOp, QueuePopOp, QueueBatchBeginOp, QueuePushDeferredOp, QueueBatchEndOp>(op)) {
        if (isa<LockOp, UnlockOp>(op)) return;
        const std::string name = op->getName().getStringRef().str();
        return unknown(args, results, where(f), name + ", which the analysis does not model");
    }
    queueOperation(args, results);
}

void PointsTo::Builder::standIns(cir::FuncOp g, llvm::SmallVectorImpl<Node> &args) {
    if (!runtimeFiles.contains(g)) return;
    const unsigned i = g.getNumArguments() >= 2 && g.getArgAttr(0, "llvm.sret") ? 1 : 0;
    auto p = i < g.getNumArguments() ? dyn_cast<cir::PointerType>(g.getArgumentTypes()[i]) : cir::PointerType();
    auto c = p ? dyn_cast<cir::RecordType>(p.getPointee()) : cir::RecordType();
    if (!runtimeType(c) || i >= args.size()) return;
    auto [it, fresh] = standInOf.try_emplace(Type(c), kNone);
    if (fresh) {
        it->second = s.addNode();
        const Object o = typedObject(c, "any " + recordName(c).str());
        standInObjects.insert(o);
        s.addressOf(it->second, s.firstLocation(o));
    }
    s.store(args[i], it->second);
    args[i] = it->second;
}

Node PointsTo::Builder::receiversOf(cir::FuncOp fn, Node objects) {
    auto it = vtablesOf.find(fn.getOperation());
    if (it == vtablesOf.end()) return objects;
    const unsigned kind = nextClass++;
    for (StringRef v : it->second) receiverKinds[kind].insert(globalObject(v));
    const Node on = s.addNode();
    s.filter(objects, on, kind);
    return on;
}

llvm::SmallVector<Node, 4> PointsTo::Builder::receivers(Operation *op, cir::FuncOp fn, llvm::ArrayRef<Node> args) {
    llvm::SmallVector<Node, 4> out(args.begin(), args.end());
    // The object is the argument the vptr was read from.
    auto ld = cast<cir::CIRCallOpInterface>(op).getIndirectCall().getDefiningOp<cir::LoadOp>();
    auto slot = ld ? ld.getAddr().getDefiningOp<cir::VTableGetVirtualFnAddrOp>() : cir::VTableGetVirtualFnAddrOp();
    auto vptr = slot ? slot.getVptr().getDefiningOp<cir::LoadOp>() : cir::LoadOp();
    auto of = vptr ? vptr.getAddr().getDefiningOp<cir::VTableGetVPtrOp>() : cir::VTableGetVPtrOp();
    if (!of) return out;
    auto call = cast<cir::CIRCallOpInterface>(op);
    for (unsigned i = 0; i < call.getNumArgOperands() && i < out.size(); ++i) {
        if (call.getArgOperand(i) != of.getSrc()) continue;
        out[i] = receiversOf(fn, out[i]);
        break;
    }
    return out;
}

void PointsTo::Builder::queueOperation(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results) {
    // The elements, by value or through what an operand points to, are what
    // the queue holds.
    const Node element = s.addNode();
    for (Node a : llvm::drop_begin(args)) {
        s.copy(a, element);
        s.loadRange(a, element, 0);
        s.storeRange(a, element, 0);
    }
    s.storeRange(args[0], element, 0);
    s.loadRange(args[0], element, 0);
    for (Node r : results) s.copy(element, r);
}

void PointsTo::Builder::build() {
    const SymbolNames names(module);
    // The type filters hold in C++ only: C reads a struct through another
    // with a common initial sequence, and has no member functions.
    if (auto lang = module->getAttr("cir.lang")) {
        std::string text;
        llvm::raw_string_ostream os(text);
        lang.print(os);
        cxx = (s.settings().typeFilters || topologyQuery) && os.str().find("cxx") != std::string::npos;
    }
    s.setFilter([this](unsigned kind, Loc l) {
        if (auto it = receiverKinds.find(kind); it != receiverKinds.end()) {
            if (l == s.anything || isMade(l)) return true;
            for (Loc v : s.holds(l))
                if (v == s.anything || isMade(v) || v == abi || it->second.contains(s.objectOf(v))) return true;
            return false;
        }
        if (auto it = vptrKinds.find(kind); it != vptrKinds.end()) return vptrMay(l, it->second.first, it->second.second);
        if (auto it = outsideThisKinds.find(kind); it != outsideThisKinds.end()) {
            const Object o = s.objectOf(l);
            // The outside's storage holds such an object only where the
            // module constructs one there (a placement new into storage the
            // outside allocated).
            if (!it->second.second && (isMade(l) || o == abiObject || o == runtimeObject))
                return constructed.contains({classOf(it->second.first), l});
            // Nor does the outside make one in storage of bytes it holds: a
            // placement new there is the module's, a construction recorded.
            return !filtered(it->second.first) || mayBe(l, it->second.first, /*bytes=*/it->second.second);
        }
        return mayBe(l, classRecord[kind]);
    });
    // The outside: what it can name, and what it makes, which it names
    // too; what is stored through "anything" may be stored into it.
    outside = s.addNode();
    outsideBytes = s.addNode();
    s.copy(outsideBytes, outside);
    madeObject = s.addOpaqueObject("outside", true);
    made = s.firstLocation(madeObject);
    s.onLocation(outside, [this](Loc l) { expose(l); });
    s.onLocation(outsideBytes, [this](Loc l) { exposeAll(l); });
    s.addressOf(outside, made);
    if (stopEarly) s.stopWhenAnything(outside);
    s.copy(s.contents(s.anything), outside);
    abiObject = s.addOpaqueObject("abi", true);
    abi = s.firstLocation(abiObject);
    readOnly.insert(abiObject);
    s.readOnly(abiObject);
    s.addressOf(s.contents(abi), abi);
    runtimeObject = s.addOpaqueObject("runtime", true);
    runtimeStorage = s.firstLocation(runtimeObject);
    module->walk([&](Operation *op) {
        if (auto vt = dyn_cast<cir::VTableAddrPointOp>(op)) {
            addAddressPoint(vt.getName(), addressPointOffset(vt.getName(), vt.getAddressPoint().getIndex(),
                                                             vt.getAddressPoint().getOffset()));
            // A constructor or destructor stores its class's group into its
            // object: the group is that class's. A record type is the class
            // itself, not its name, which two units' classes of anonymous
            // namespaces may share.
            auto g = vt->getParentOfType<cir::FuncOp>();
            auto self = g && (g.isCxxConstructor() || g.isCxxDestructor()) && g.getNumArguments() > 0
                            ? dyn_cast<cir::PointerType>(g.getArgument(0).getType())
                            : cir::PointerType();
            auto rec = self ? dyn_cast<cir::RecordType>(self.getPointee()) : cir::RecordType();
            auto sym = symbolIn<cir::GlobalOp>(module, vt.getName());
            if (sym && !sym.isDeclaration()) {
                auto &storers = vtableStorers[globalObject(vt.getName())];
                if (!rec) storers.push_back(cir::RecordType()), storers.push_back(cir::RecordType());
                else if (!llvm::is_contained(storers, rec)) storers.push_back(rec);
            }
        }
        if (auto g = dyn_cast<cir::GlobalOp>(op); g && !g.isDeclaration() && g.getInitialValue() &&
                                                   (g.getSymName().starts_with("_ZTV") || g.getSymName().starts_with("_ZTC")))
            g.getInitialValue()->walk([&](cir::GlobalViewAttr gv) {
                if (auto f = symbolIn<cir::FuncOp>(module, gv.getSymbol().getValue())) {
                    auto &groups = vtablesOf[f.getOperation()];
                    if (!llvm::is_contained(groups, g.getSymName())) groups.push_back(g.getSymName());
                }
            });
        if (auto g = dyn_cast<cir::GlobalOp>(op); g && g.getSymName().starts_with("_ZTT") && g.getInitialValue())
            g.getInitialValue()->walk([&](cir::GlobalViewAttr gv) {
                auto idx = gv.getIndices();
                const int64_t i0 = idx && idx.size() > 0 ? cast<IntegerAttr>(idx[0]).getInt() : 0;
                const int64_t i1 = idx && idx.size() > 1 ? cast<IntegerAttr>(idx[1]).getInt() : 0;
                addAddressPoint(gv.getSymbol().getValue(), addressPointOffset(gv.getSymbol().getValue(), i0, i1));
            });
        for (NamedAttribute a : op->getAttrs())
            a.getValue().walk([&](cir::MethodAttr m) { virtualMethods |= !m.getSymbol(); });
    });

    for (cir::GlobalOp g : module.getOps<cir::GlobalOp>()) global(g);
    module.walk([&](cir::GlobalOp g) {
        for (Region &r : g->getRegions()) r.walk([&](Operation *op) { visit(op, cir::FuncOp()); });
    });
    for (cir::FuncOp f : module.getOps<cir::FuncOp>()) {
        // A function a linked file names, or an alias of one, may be called
        // by that file's code.
        // The runtime's own (the wrapper of a thread-local variable) are
        // called by its code alone.
        const bool named = topologyQuery ? !runtimeFiles.contains(f) &&
                                               symbolElsewhere(f.getSymName(), f.getLinkage(), /*function=*/true)
                                         : world && !cir::isLocalLinkage(f.getLinkage()) && world->namesFunction(f);
        if (named) {
            const std::string by = !world->namesFunction(f) ? "another file of the program may name "
                                                            : "a file linked with this one names ";
            cir::FuncOp target = throughAliases(module, f);
            exposeFunction(target, by + where(f) +
                                       (target && target != f ? ", an alias of " + where(target) : std::string()));
        }
        if (f.getBody().empty() || isRuntime(f) || own(f)) continue;
        // main is called by the C library, with its own values.
        if (f.getSymName() == "main")
            for (BlockArgument a : f.getBody().front().getArguments())
                s.copy(taken("main is handed a value that may point to it by the C library"), node(a));
        f.getBody().walk([&](Operation *op) { visit(op, f); });
    }
    s.solve();
    if (s.stopped()) return;  // the outside may name anything: decided
    // A virtual call that may reach a function of a vtable only declared
    // here goes to the module's functions only if every vptr it may read
    // holds one vtable defined here and nothing else; any other such call
    // calls code the pass does not see. A place may hold objects of
    // several classes over time ([basic.life]: storage is reused), and a
    // vptr that holds a declared vtable and a defined one is either a
    // derived object whose base's vtable was overwritten or storage reused
    // for a library class, which the sets cannot tell apart.
    // A vptr that holds a declared vtable and defined ones is decided by
    // the complete objects constructed in the object it is in: if every one
    // is of a class whose vtable is defined here, the declared vtables were
    // stored by base-subobject constructors and overwritten; a complete
    // object of a class whose vtable is declared there (storage reused, a
    // member of a library class), or none seen, leaves the call to the
    // outside.
    auto libraryBuilt = [&](Loc vp) {
        if (vp == s.anything || isMade(vp)) return true;
        bool defined = false, declared = false;
        for (Loc v : s.holds(vp)) {
            if (v == s.anything || isMade(v)) return true;
            const Object o = s.objectOf(v);
            if (v == abi || declaredTables.contains(o)) declared = true;
            else if (moduleVtables.contains(o)) defined = true;
            else return true;
        }
        if (!defined) return true;
        if (!declared) return false;
        auto it = completeAt.find(s.objectOf(vp));
        if (it == completeAt.end() || it->second.empty()) return true;
        for (Operation *ctor : it->second)
            if (storesDeclared(cast<cir::FuncOp>(ctor))) return true;
        return false;
    };
    auto abiPass = [&]() {
        bool changed = false;
        for (size_t i = 0; i < abiCalls.size(); ++i) {
            AbiCall &ac = abiCalls[i];
            if (ac.done) continue;
            if (ac.vptr != kNone) {
                // A vptr read from nowhere the sets know of is the outside's.
                bool library = s.pointsTo(ac.vptr).empty();
                for (Loc vp : s.pointsTo(ac.vptr)) library |= libraryBuilt(vp);
                if (!library) continue;
            }
            ac.done = true;
            if (!unknownSites.insert(ac.site).second) continue;
            visiting = ac.site;
            unknown(ac.args, ac.results, where(ac.site->getParentOfType<cir::FuncOp>()),
                    "a virtual call that may reach a class whose vtable is only declared here");
            changed = true;
        }
        return changed;
    };
    for (bool changed = true; changed;) {
        changed = releaseHeld();
        changed |= addDistances();
        changed |= addDecisions();
        changed |= abiPass();
        if (changed) s.solve();
    }
}

std::string PointsTo::Builder::where(Operation *op) {
    std::string out = op->getName().getStringRef().str();
    if (auto f = op->getParentOfType<cir::FuncOp>()) out += " in " + where(f);
    Location loc = op->getLoc();
    while (auto fl = dyn_cast<FusedLoc>(loc)) {
        if (fl.getLocations().empty()) break;
        loc = fl.getLocations().front();
    }
    if (auto fl = dyn_cast<FileLineColLoc>(loc))
        out += ", " + llvm::sys::path::filename(fl.getFilename().getValue()).str() + ":" + std::to_string(fl.getLine());
    return out;
}

std::optional<std::string> PointsTo::Builder::programCause(Object o) {
    // Breadth first from the object to what holds its address, what holds
    // that, and so on, to the first thing the program's own code hands over.
    auto library = [](StringRef why) {
        return why.starts_with("wtc::") || why.split(" hands ").first.contains("std::");
    };
    llvm::SmallVector<Object, 8> work{o};
    llvm::DenseSet<Object> seen{o};
    for (size_t i = 0; i < work.size() && i < 64; ++i) {
        auto fields = s.fieldsOf(work[i]);
        for (auto &[n, why] : roots)
            if (!library(why) && llvm::any_of(fields, [&](auto &f) { return s.pointsTo(n).test(f.second); }))
                return why;
        if (auto it = rootGlobals.find(work[i]); it != rootGlobals.end()) return it->second;
        for (Loc y : s.pointsTo(outside)) {
            if (y == s.anything || isMade(y) || seen.contains(s.objectOf(y))) continue;
            const LocSet held = s.holds(y);
            if (llvm::any_of(fields, [&](auto &f) { return held.test(f.second); })) {
                seen.insert(s.objectOf(y));
                work.push_back(s.objectOf(y));
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string> PointsTo::Builder::cause(Loc l, unsigned depth) {
    if (isMade(l)) return std::nullopt;  // answer() searches the edges back
    const Object o = s.objectOf(l);
    llvm::SmallVector<Loc, 8> all;
    for (auto &[off, x] : s.fieldsOf(o)) all.push_back(x);
    // A root that names its allocation; a global the outside names.
    for (auto &[n, why] : roots)
        for (Loc x : all)
            if (s.pointsTo(n).test(x)) return why;
    if (auto it = rootGlobals.find(o); it != rootGlobals.end()) return it->second;
    // Held by a location the outside names: that location's cause.
    if (depth < 4)
        for (Loc y : s.pointsTo(outside)) {
            if (y == s.anything || s.objectOf(y) == o) continue;
            const LocSet held = s.holds(y);
            if (llvm::any_of(all, [&](Loc x) { return held.test(x); }))
                if (auto c = cause(y, depth + 1)) return c;
        }
    return std::nullopt;
}

// A string keeps a pointer to its own buffer, and a std::function calls the
// closure in its own; a container of numbers, strings or the queue's
// elements keeps them in memory of its own, and copies an argument into it. None hands its object's address to
// anyone, nor an argument's, whichever of its functions runs. What a
// closure does with its own address ends with it, at the next element
// assigned over it; what the program's own copy, comparison or hash, which a
// container runs on an argument, does with its address is taken to be
// nothing (docs/lifting.md, "Where a pop puts the element"). Of
// std::function's functions only the object is trusted: another argument
// goes to the closure.
bool PointsTo::Builder::holdsValues(cir::FuncOp g, unsigned arg) {
    if (!systemCode(g.getLoc()) || arg >= g.getNumArguments()) return false;
    StringRef n = g.getSymName();
    if (!n.consume_front("_ZNK") && !n.consume_front("_ZN")) return false;
    auto p = dyn_cast<cir::PointerType>(g.getArgumentTypes()[arg]);
    auto c = p ? dyn_cast<cir::RecordType>(p.getPointee()) : cir::RecordType();
    const std::string t = c && c.getName() ? classKey(c) : std::string();
    if (n.starts_with("St7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE"))
        return t == squashSpaces("std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char>>");
    if (n.starts_with("St8function") || n.starts_with("St14_Function_base"))
        return (StringRef(t).starts_with("std::function<") || t == "std::_Function_base") && thisArg(g) == arg;
    static const char *const containers[] = {"St6vectorI", "St5dequeI", "St3mapI", "St8multimapI", "St3setI",
                                             "St8multisetI", "St13unordered_mapI", "St13unordered_setI",
                                             "St7__cxx114listI"};
    if (llvm::none_of(containers, [&](const char *k) { return n.starts_with(k); })) return false;
    // Its object: the first argument, after a returned object's address.
    // (Not by thisArg, which compares names: a map's class is spelt `const
    // K` in the one place and `K const` in the other.)
    const unsigned self = g.getArgAttr(0, "llvm.sret") ? 1 : 0;
    auto box = self < g.getNumArguments() ? dyn_cast<cir::PointerType>(g.getArgumentTypes()[self]) : cir::PointerType();
    auto br = box ? dyn_cast<cir::RecordType>(box.getPointee()) : cir::RecordType();
    if (!br || !br.getName()) return false;
    const std::string name = classKey(br);
    if (arg == self) return t == name;
    const std::string base = nameOf(g.getSymName()).base;
    static const llvm::StringSet<> copies = {"push_back",   "push_front",  "insert",      "operator[]",      "at",
                                             "find",        "count",       "erase",       "assign",          "resize",
                                             "lower_bound", "upper_bound", "equal_range", "contains"};
    // These build an element from their arguments: from one of its own class,
    // or a map's from its key and its value, it is a copy or a move; from
    // more, a constructor of the program's, which may keep their address.
    static const llvm::StringSet<> builds = {"emplace", "emplace_back", "emplace_front", "try_emplace", "insert_or_assign"};
    const bool map = n.starts_with("St3mapI") || n.starts_with("St8multimapI") || n.starts_with("St13unordered_mapI");
    const bool copy = copies.contains(base) || (builds.contains(base) && g.getNumArguments() == self + (map ? 3 : 2));
    // Another container of the class, copied or swapped whole.
    const bool whole = t == name && (g.isCxxConstructor() || base == "operator=" || base == "swap");
    if (arg < self || !p || !(copy || whole)) return false;
    // What it keeps, its element or its key and value, each a number, a
    // string or the queue's element, so that nothing in it is a reference
    // to an argument (a std::reference_wrapper, a view); and the argument
    // one of those.
    llvm::SmallVector<std::string, 5> targs;
    unsigned depth = 0;
    for (char ch : recordName(br)) {
        if (ch == '<' && depth++ == 0) {
            targs.emplace_back();
            continue;
        }
        if (ch == '>' && --depth == 0) break;
        if (ch == ',' && depth == 1) targs.emplace_back();
        else if (depth && !(ch == ' ' && targs.back().empty())) targs.back() += ch;
    }
    // Its elements built by std::allocator, not by code of the program's.
    if (targs.empty() || !StringRef(targs.back()).starts_with("std::allocator<")) return false;
    if (whole) return true;
    if (targs.size() < (map ? 2u : 1u)) return false;
    targs.resize(map ? 2 : 1);
    static const llvm::StringSet<> numbers = {"bool", "char", "signed char", "unsigned char", "short", "unsigned short", "int",
                                              "unsigned int", "long", "unsigned long", "long long", "unsigned long long",
                                              "float", "double"};
    auto er = dyn_cast_or_null<cir::RecordType>(query->elementType);
    const std::string element = er && er.getName() ? classKey(er) : std::string();
    const std::string text = squashSpaces("std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char>>");
    for (const std::string &k : targs)
        if (!numbers.contains(k) && squashSpaces(k) != text && (element.empty() || squashSpaces(k) != element)) return false;
    if (c) return llvm::any_of(targs, [&](const std::string &k) { return squashSpaces(k) == t; });
    // A number is the element, or a map's key, the first argument.
    return isa<cir::IntType, cir::BoolType>(p.getPointee()) && numbers.contains(targs.front()) && (!map || arg == self + 1);
}

PointsTo::Builder::Kept PointsTo::Builder::keeps(cir::FuncOp g, unsigned arg, bool whole) {
    if (!g || own(g) || isRuntime(g) || replacedElsewhere(g)) return {};
    // It hands back a pointer into the value, which is part of it, or the
    // object itself.
    if (holdsValues(g, arg)) {
        auto to = g.getFunctionType().getReturnTypes();
        return {false, !to.empty() && to.front() == g.getArgumentTypes()[arg]};
    }
    // A pure virtual function's slot: a call of it ends the program.
    if (g.getSymName() == "__cxa_pure_virtual") return {false, false};
    if (g.getBody().empty() || arg >= g.getNumArguments()) return {};
    auto [it, fresh] = keepsArg.try_emplace({g, arg, whole});
    if (!fresh) return it->second;
    llvm::SetVector<Operation *> there;
    llvm::DenseSet<Value> seen;
    const bool returned = handsOn(g.getBody().front().getArgument(arg), whole, true, there, seen);
    return keepsArg[{g, arg, whole}] = Kept{!there.empty(), returned || !there.empty()};
}

bool PointsTo::Builder::handsOn(Value address, bool whole, bool inside, llvm::SetVector<Operation *> &at,
                                llvm::DenseSet<Value> &seen) {
    // `inside`: a function called with the address, one operation of which
    // is enough; else every operation of the function that makes the local.
    llvm::SmallVector<Value, 16> work{address};
    seen.insert(address);
    auto derived = [&](Value v) {
        if (seen.insert(v).second) work.push_back(v);
    };
    // Whether a slot is a local the program keeps the pointer in (a
    // reference, a parameter's own copy): only loads and stores of it whole.
    auto cell = [](Value slot) {
        auto a = slot.getDefiningOp<cir::AllocaOp>();
        return a && llvm::all_of(a.getResult().getUses(), [](OpOperand &u) {
            Operation *o = u.getOwner();
            if (auto st = dyn_cast<cir::StoreOp>(o)) return st.getAddr() == u.get();
            return isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(o);
        });
    };
    // The object an address is in, through steps within it.
    auto base = [](Value v) {
        while (Operation *o = v.getDefiningOp()) {
            if (auto gm = dyn_cast<cir::GetMemberOp>(o)) v = gm.getAddr();
            else if (isa<cir::BaseClassAddrOp>(o)) v = o->getOperand(0);
            else if (auto c = dyn_cast<cir::CastOp>(o);
                     c && (c.getKind() == cir::CastKind::bitcast || c.getKind() == cir::CastKind::array_to_ptrdecay))
                v = c.getSrc();
            else break;
        }
        return v;
    };
    // Whether an address is in the element for certain: by steps within it
    // from `address`, and through slots written once.
    auto isElement = [&](Value v) {
        for (unsigned hop = 0; hop < 16; ++hop) {
            v = base(v);
            if (v == address) return true;
            auto ld = v.getDefiningOp<cir::LoadOp>();
            if (!ld || !cell(ld.getAddr())) return false;
            Value only;
            for (Operation *u : ld.getAddr().getUsers())
                if (auto st = dyn_cast<cir::StoreOp>(u)) {
                    if (only) return false;
                    only = st.getValue();
                }
            if (!only) return false;
            v = only;
        }
        return false;
    };
    bool returned = false;
    for (size_t i = 0; i < work.size(); ++i) {
        if (inside && !at.empty()) return true;
        for (OpOperand &u : work[i].getUses()) {
            Operation *o = u.getOwner();
            if (isa<cir::LoadOp, cir::CopyOp, cir::CmpOp, cir::LifetimeStartOp, cir::LifetimeEndOp, cir::MemCpyOp,
                    cir::MemSetOp>(o))
                continue;
            if (auto st = dyn_cast<cir::StoreOp>(o)) {
                if (st.getValue() != u.get()) continue;
                if (cell(st.getAddr())) {
                    for (Operation *l : st.getAddr().getUsers())
                        if (auto ld = dyn_cast<cir::LoadOp>(l)) derived(ld.getResult());
                    continue;
                }
                // A pointer the element keeps to itself is part of its
                // value. Where the element is a part of a larger object, one
                // kept in another part is not.
                if (whole && isElement(st.getAddr())) continue;
                at.insert(o);
                continue;
            }
            if (isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::DerivedClassAddrOp, cir::PtrStrideOp,
                    cir::GetElementOp>(o)) {
                derived(o->getResult(0));
                continue;
            }
            if (auto c = dyn_cast<cir::CastOp>(o)) {
                if (c.getKind() == cir::CastKind::ptr_to_bool) continue;
                if (c.getKind() == cir::CastKind::bitcast || c.getKind() == cir::CastKind::array_to_ptrdecay)
                    derived(c.getResult());
                else
                    at.insert(o);
                continue;
            }
            if (auto call = dyn_cast<cir::CallOp>(o)) {
                // The argument, of a call through a pointer too, whose first
                // operand is the pointer.
                const unsigned first = o->getNumOperands() - call.getArgOperands().size();
                if (u.getOperandNumber() < first) {
                    at.insert(o);
                    continue;
                }
                const unsigned arg = u.getOperandNumber() - first;
                cir::FuncOp g = call.isIndirect() ? cir::FuncOp() : lookupCallee(call);
                Kept to;
                if (call.isIndirect()) {
                    // The functions the solution links it to, if it is sure
                    // of them.
                    if (!unknownSites.contains(o) && !abiCallSites.contains(o)) {
                        bool any = false;
                        to = {false, false};
                        for (auto &[site, fn] : linked)
                            if (site == o) {
                                any = true;
                                const Kept k = keeps(cast<cir::FuncOp>(fn), arg, whole);
                                to.kept |= k.kept, to.returned |= k.returned;
                            }
                        if (!any) to = {};
                    }
                } else if (g && own(g)) {
                    // An own function takes the element through it, or puts
                    // one there; the queue's object is no destination.
                    const std::optional<unsigned> dest = query->destination ? query->destination(g) : std::nullopt;
                    const std::optional<unsigned> self = query->self ? query->self(g) : std::nullopt;
                    auto pt = dyn_cast<cir::PointerType>(call.getArgOperand(arg).getType());
                    if ((!self || *self != arg) &&
                        ((dest && *dest == arg) || (query->elementType && pt && pt.getPointee() == query->elementType)))
                        continue;
                } else if (g && g.getBody().empty() && certainlyLibrary(g) &&
                           !(query->definedElsewhere && query->definedElsewhere(g.getSymName()))) {
                    const LibModel m = libraryModel(g);
                    switch (m.kind) {
                    case Lib::Inert:
                    case Lib::FirstArg:
                    case Lib::Copy:
                    case Lib::FromString:
                    case Lib::WriteOut:
                    case Lib::ReadIn:
                        to.kept = false;
                        break;
                    case Lib::Insert:
                        to = {arg != 1, arg != 1};  // the text, not the stream
                        break;
                    case Lib::Print:
                    case Lib::PrintTo:
                        // The text it points to, not the address (%p).
                        if (arg < m.arg) to.kept = m.kind == Lib::Print;
                        else if (arg == m.arg) to.kept = false;
                        else if (auto conv = conversions(call.getArgOperand(m.arg)); conv && arg - m.arg - 1 < conv->size())
                            to.kept = (*conv)[arg - m.arg - 1] != 's';
                        break;
                    default:
                        to = keeps(g, arg, whole);  // a string's
                        break;
                    }
                } else {
                    to = keeps(g, arg, whole);
                }
                if (to.kept) at.insert(o);
                if (to.returned && call->getNumResults() && isa<cir::PointerType>(call->getResult(0).getType()))
                    derived(call->getResult(0));
                continue;
            }
            // A function called with it that returns it: its caller follows
            // the result.
            if (inside && isa<cir::ReturnOp>(o)) {
                returned = true;
                continue;
            }
            at.insert(o);
        }
    }
    return returned;
}

bool PointsTo::Builder::ownUntilHere(Operation *call, unsigned arg, bool whole, unsigned depth) {
    auto op = dyn_cast_or_null<cir::CallOp>(call);
    cir::FuncOp f = op ? op->getParentOfType<cir::FuncOp>() : cir::FuncOp();
    if (!f || depth > 8 || arg >= op.getArgOperands().size()) return false;
    // Structured code only: with a jump, a longjmp back into the function
    // among them, or a coroutine another thread may resume, before and after
    // are not to be read off the regions.
    if (f.walk([](Operation *o) {
             static const llvm::StringSet<> jumps = {"cir.goto",        "cir.label", "cir.indirect_goto", "cir.indirect_br",
                                                     "cir.block_address", "cir.br",  "cir.brcond",      "cir.await",
                                                     "cir.coro.body",   "cir.eh.setjmp"};
             if (jumps.contains(o->getName().getStringRef())) return WalkResult::interrupt();
             if (auto c = dyn_cast<cir::CallOp>(o); c && !c.isIndirect())
                 if (auto g = c.getCallee(); g && (g->contains("setjmp") || *g == "getcontext" || *g == "swapcontext"))
                     return WalkResult::interrupt();
             return WalkResult::advance();
         }).wasInterrupted())
        return false;
    Value root = op.getArgOperand(arg);
    std::optional<unsigned> param;
    for (;;) {
        if (auto gm = root.getDefiningOp<cir::GetMemberOp>()) root = gm.getAddr(), whole = false;
        else if (auto b = root.getDefiningOp<cir::BaseClassAddrOp>()) root = b->getOperand(0), whole = false;
        else if (auto ld = root.getDefiningOp<cir::LoadOp>()) {
            // A parameter, or a reference, kept in a slot written once.
            auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
            Value only;
            if (!slot) return false;
            for (OpOperand &u : slot.getResult().getUses()) {
                if (auto st = dyn_cast<cir::StoreOp>(u.getOwner()); st && st.getAddr() == u.get() && !only)
                    only = st.getValue();
                else if (!isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u.getOwner())) return false;
            }
            if (!only) return false;
            root = only;
        } else break;
    }
    auto local = root.getDefiningOp<cir::AllocaOp>();
    if (!local) {
        auto a = dyn_cast<BlockArgument>(root);
        if (!a || a.getOwner() != &f.getBody().front()) return false;
        param = a.getArgNumber();
    }
    llvm::SetVector<Operation *> at;
    llvm::DenseSet<Value> seen;
    handsOn(root, whole, false, at, seen);
    // Another name of the object among the arguments of a call that pops
    // into it: the callee may hand it on by that one first.
    for (auto [i, v] : llvm::enumerate(op.getArgOperands()))
        if (i != arg && (seen.contains(v) || v == root)) return false;
    // Handing it on is harmless once the element is in: whoever gets the
    // address then gets it from this thread, after the pop. So none may come
    // before the pop within one lifetime of the local.
    auto childIn = [](Operation *o, Block *b) {
        while (o && o->getBlock() != b) o = o->getParentOp();
        return o;
    };
    for (Operation *u : at) {
        Operation *loop = nullptr;  // the innermost loop around both
        for (Operation *p = op->getParentOp(); p && p != f; p = p->getParentOp())
            if (isa<cir::LoopOpInterface>(p) && p->isAncestor(u)) {
                loop = p;
                break;
            }
        if (loop) {
            // Every turn makes the local anew before the pop.
            bool anew = false;
            auto starts = [&](Operation *m) {
                if (!loop->isProperAncestor(m)) return;
                Operation *c = childIn(op, m->getBlock());
                anew |= c && c != m && m->isBeforeInBlock(c);
            };
            if (local) {
                starts(local);
                for (Operation *m : local.getResult().getUsers())
                    if (isa<cir::LifetimeStartOp>(m)) starts(m);
            }
            if (!anew) return false;
        }
        if (u == op) continue;
        Operation *common = op->getParentOp();
        while (!common->isProperAncestor(u)) common = common->getParentOp();
        Region *ru = nullptr, *rp = nullptr;
        for (Region &r : common->getRegions()) {
            if (r.isAncestor(u->getParentRegion())) ru = &r;
            if (r.isAncestor(op->getParentRegion())) rp = &r;
        }
        if (ru != rp) {
            if (isa<cir::IfOp, cir::TernaryOp>(common)) continue;  // one or the other
            if (isa<cir::CleanupScopeOp, cir::TryOp>(common) && rp->getRegionNumber() < ru->getRegionNumber()) continue;
            return false;
        }
        Operation *pu = nullptr, *pp = nullptr;
        for (Block &b : *ru) {
            if (Operation *x = childIn(u, &b)) pu = x;
            if (Operation *x = childIn(op, &b)) pp = x;
        }
        if (!pu || !pp || pu->getBlock() != pp->getBlock() || !pp->isBeforeInBlock(pu)) return false;
    }
    if (local) return true;
    // A parameter: every caller's own until its call, which counts as one
    // that hands it on if this function does.
    auto uses = SymbolTable::getSymbolUses(f, module);
    if (!uses || replacedElsewhere(f) || isEntryPoint(f) || exposedFunctions.contains(f) ||
        (query->namesFunction && query->namesFunction(f)))
        return false;  // called from code not seen, with an object of its own
    bool any = SymbolTable::symbolKnownUseEmpty(f, module);  // nobody calls it: the pop never runs
    for (const SymbolTable::SymbolUse &u : *uses) {
        auto c = dyn_cast<cir::CallOp>(u.getUser());
        if (!c || c.isIndirect() || lookupCallee(c) != f || !ownUntilHere(c, *param, whole, depth + 1)) return false;
        any = true;
    }
    return any;
}

// Whether another thread may come by the address of a destination: every
// object reached, through what its locations hold, from what threads share.
// What is left is a local, or memory a thread allocated, that only the
// thread's own locals lead to.
std::optional<std::string> PointsTo::Builder::sharedDestination() {
    if (destinations.empty()) return std::nullopt;
    llvm::DenseMap<Object, const char *> shared;
    std::vector<std::pair<Object, const char *>> work;
    auto reach = [&](Object o, const char *why) {
        if (shared.try_emplace(o, why).second) work.push_back({o, why});
    };
    bool all = false;  // a shared place holds "anything"
    auto reachAll = [&](const LocSet &ls, const char *why) {
        for (Loc l : ls) {
            if (l == s.anything) all = true;
            else reach(s.objectOf(l), why);
        }
    };
    llvm::DenseSet<Object> locals;
    for (auto &[op, o] : allocas) locals.insert(o);
    for (auto &[op, o] : temporaries) locals.insert(o);  // a value of the thread's own
    llvm::DenseSet<Object> global;
    for (auto &g : globals) global.insert(g.second);
    // Allocated memory is shared once something shared leads to it: a
    // thread comes by its address no other way.
    llvm::DenseSet<Object> allocated;
    for (auto &[op, o] : heaps) allocated.insert(o);
    for (Object o = 0; o < s.numObjects(); ++o)
        if (!locals.contains(o) && !allocated.contains(o))
            reach(o, global.contains(o) ? "a global leads to it" : "code the pass does not see may name it");
    // An integer made back into a pointer is one to anything the module
    // made an integer of.
    if (intToPtr) reachAll(s.pointsTo(exposedNode()), "its address is made an integer");
    for (Node n : startedWith) reachAll(s.pointsTo(n), "a thread or a callback is started with its address");
    if (elementsNode != kNone) reachAll(s.pointsTo(elementsNode), "an element leads to it");
    reachAll(s.pointsTo(outside), "code the pass does not see may name it");
    for (size_t i = 0; i < work.size() && !all; ++i) {
        const auto [o, why] = work[i];
        for (auto &[off, l] : s.fieldsOf(o)) reachAll(s.holds(l), why);
    }
    for (auto &[n, site, arg, cells] : destinations) {
        std::optional<bool> own;
        // Nothing at all: the call never runs, or the sets lost it.
        if (s.pointsTo(n).empty() && !(!cells && ownUntilHere(site, arg)) && !cells) {
            auto f = site ? site->getParentOfType<cir::FuncOp>() : cir::FuncOp();
            return (f ? where(f) : std::string("a call")) + " has an element put into memory, which another thread may reach (the "
                   "analysis does not know which)";
        }
        for (Loc l : s.pointsTo(n)) {
            const char *why = l == s.anything ? "its address may be any"
                              : isMade(l)     ? "it may be memory of code the pass does not see"
                              : all           ? "the analysis cannot tell what other threads reach"
                                              : shared.lookup(s.objectOf(l));
            if (!why) continue;
            if (!own) own = !cells && ownUntilHere(site, arg);
            if (*own) break;
            auto f = site ? site->getParentOfType<cir::FuncOp>() : cir::FuncOp();
            return (f ? where(f) : std::string("a call")) + " has an element put into " +
                   (l == s.anything || isMade(l) ? std::string("memory") : locationName(l)) +
                   ", which another thread may reach (" + why + ")";
        }
    }
    return std::nullopt;
}

EscapeResult PointsTo::Builder::answer() {
    EscapeResult r;
    LocSet objects;
    // The work budget spent, the sets are incomplete: refused whatever
    // they hold.
    if (s.budgetSpent()) {
        r.escape = "the points-to analysis spent its work budget of " + std::to_string(s.settings().workBudget) +
                   " steps (the option work-budget) before its sets were complete, so code the pass does not see "
                   "may name anything";
        return r;
    }
    for (Node n : objectNodes) objects |= s.pointsTo(n);
    if (!s.stopped()) r.sharedDestination = sharedDestination();
    // Stopped early, the sets are incomplete, but the outside may name
    // anything: refused whatever the objects are.
    if (objects.empty() && !s.stopped()) return r;
    const LocSet &named = s.pointsTo(outside);
    auto nested = [&](std::string why) {
        // A function whose address reaches the outside: why it does.
        for (auto &e : exposureWhy)
            if (StringRef(why).starts_with(e.getKey())) {
                Loc at = kNone;
                if (auto it = functions.find(e.getValue().getOperation()); it != functions.end())
                    at = s.firstLocation(it->second);
                if (at != kNone)
                    if (auto c = cause(at, 1))
                        return e.getKey().str() + " (" + *c + ")" + why.substr(e.getKey().size());
            }
        return why;
    };
    auto describe = [&](Loc l) {
        const Object o = s.objectOf(l);
        std::string d = "; the object: " + locationName(l);
        if (s.isCollapsed(o)) {
            d += ", collapsed by " + std::string(s.collapsedBy(o));
            if (unsigned at = s.collapseSite(o); at < sites.size()) d += ", at " + where(sites[at]);
        }
        return d;
    };
    if (named.test(s.anything) || objects.test(s.anything)) {
        r.escape = std::string("the sets the analysis keeps grew past their bound, so code the pass does not see may "
                               "name anything");
        if (!s.stopped()) r.reread = reread();
        return r;
    }
    // A value the outside makes among what the operations are handed: the
    // first reason found by the edges back from them, or the location the
    // outside names it was loaded from.
    if (objects.test(made)) {
        llvm::DenseMap<Node, llvm::SmallVector<Node, 4>> pred;
        s.forEachEdge([&](Node a, Node b) { pred[b].push_back(a); });
        llvm::DenseMap<Node, std::string> takenAt;
        for (auto &[n, why] : takenWhy) takenAt.try_emplace(s.representative(n), why);
        llvm::DenseMap<Node, Loc> contentsOf;
        for (Loc y : named)
            if (y != s.anything && !isMade(y)) contentsOf.try_emplace(s.representative(s.contents(y)), y);
        std::vector<Node> work;
        llvm::DenseSet<Node> seen;
        for (Node n : objectNodes)
            if (s.pointsTo(n).test(made) && seen.insert(s.representative(n)).second) work.push_back(s.representative(n));
        std::optional<std::string> why;
        for (size_t i = 0; i < work.size() && !why; ++i) {
            const Node n = work[i];
            if (auto it = takenAt.find(n); it != takenAt.end()) why = it->second;
            else if (auto c = contentsOf.find(n); c != contentsOf.end()) {
                auto inner = cause(c->second);
                why = "a value its operations are handed is loaded from " + locationName(c->second) +
                      ", which code the pass does not see may write" + (inner ? " (" + *inner + ")" : std::string());
            }
            for (Node p : pred.lookup(n))
                if (s.pointsTo(p).test(made) && seen.insert(p).second) work.push_back(p);
        }
        r.escape = nested(why ? *why : std::string("a value its operations are handed may come from code the pass "
                                                   "does not see"));
        r.reread = reread();
        return r;
    }
    for (Loc l : objects) {
        bool reached = isMade(l);
        if (!reached)
            for (auto &[off, x] : s.fieldsOf(s.objectOf(l)))
                if (named.test(x)) {
                    reached = true;
                    break;
                }
        if (!reached) continue;
        std::optional<std::string> c = cause(l);
        r.escape = nested(c ? *c : std::string("code the pass does not see may name it")) + describe(l);
        break;
    }
    r.reread = reread();
    return r;
}

bool PointsTo::Builder::wholeBytes(Value v, unsigned depth) {
    if (depth > 4) return false;
    for (OpOperand &u : v.getUses()) {
        Operation *o = u.getOwner();
        if (isa<cir::CmpOp, cir::MemSetOp, cir::MemCpyOp, cir::MemMoveOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(o))
            continue;
        if (auto cv = dyn_cast<cir::CastOp>(o); cv && isa<cir::PointerType>(cv.getResult().getType())) {
            auto p = cast<cir::PointerType>(cv.getResult().getType());
            if (isa<cir::VoidType>(p.getPointee()) && wholeBytes(cv.getResult(), depth + 1)) continue;
            return false;
        }
        if (auto call = dyn_cast<cir::CallOp>(o)) {
            cir::FuncOp g = lookupCallee(call);
            StringRef n = g ? g.getSymName() : StringRef();
            if (n == "memset" || n == "memcpy" || n == "memmove" || n == "free" || n.starts_with("_ZdlPv") ||
                n.starts_with("_ZdaPv"))
                continue;
        }
        return false;
    }
    return true;
}

std::optional<std::string> PointsTo::Builder::reread() {
    // The module itself reading the object as another type: a cast of a
    // value that may point to it to a pointer to another type than its
    // own, a record that holds it, void or a byte; a cast of a value that
    // may point to a slot holding a pointer to it; a union's member read
    // as another pointer type; a pointer to it copied into a pointer of
    // another type. As the unification analysis did (docs/lifting.md), by
    // the sets: a value "may point to it" when its set holds the object.
    LocSet objects;
    for (Node n : objectNodes) objects |= s.pointsTo(n);
    // Only the module's own objects: "anything" and the outside's values
    // are refused by escaping already.
    objects.reset(s.anything);
    objects.reset(made);
    if (objects.empty()) return std::nullopt;
    // By allocation, not by location: an object that collapses late leaves
    // a location the object's set keeps beside the one the rest now holds.
    llvm::DenseSet<Object> allocations;
    for (Loc l : objects) allocations.insert(s.objectOf(l));
    auto inAllocation = [&](Loc l) { return l != s.anything && !isMade(l) && allocations.contains(s.objectOf(l)); };
    auto pointsToObject = [&](Value v) {
        const Node n = nodeOf(v);
        if (n == kNone) return false;
        for (Loc l : s.pointsTo(n))
            if (inAllocation(l)) return true;
        return false;
    };
    auto slotHoldsObject = [&](Value v) {
        const Node n = nodeOf(v);
        if (n == kNone) return false;
        for (Loc l : s.pointsTo(n)) {
            if (l == s.anything) continue;
            for (Loc x : s.holds(l))
                if (inAllocation(x)) return true;
        }
        return false;
    };
    auto isByte = [](Type t) {
        auto i = dyn_cast_or_null<cir::IntType>(t);
        return i && i.getWidth() == 8;
    };
    auto allowed = [&](Type t) { return t && query->allowedPointee && query->allowedPointee(t); };
    auto typedAsObject = [&](Type t) { return t && !isa<cir::VoidType>(t) && allowed(t); };
    auto program = [&](Operation *op, cir::FuncOp f) {
        if (!systemCode(op->getLoc())) return true;
        if (!f) return false;
        Name n = nameOf(f.getSymName());
        return StringRef(n.base).ends_with("pointer_cast");
    };
    auto typeName = [](Type to) {
        std::string t;
        llvm::raw_string_ostream os(t);
        if (auto r = dyn_cast<cir::RecordType>(to); r && r.getName()) os << r.getName().getValue();
        else if (auto i = dyn_cast<cir::IntType>(to))
            os << (i.isSigned() ? "a signed " : "an unsigned ") << i.getWidth() << "-bit integer";
        else if (auto p = dyn_cast<cir::PointerType>(to);
                 p && isa<cir::RecordType>(p.getPointee()) && cast<cir::RecordType>(p.getPointee()).getName())
            os << cast<cir::RecordType>(p.getPointee()).getName().getValue() << " *";
        else if (isa<cir::FuncType>(to)) os << "a function";
        else os << to;
        return t;
    };
    for (auto &[c, f] : casts) {
        auto fromPtr = dyn_cast<cir::PointerType>(c.getSrc().getType());
        Type from = fromPtr ? fromPtr.getPointee() : Type();
        Type to = cast<cir::PointerType>(c.getResult().getType()).getPointee();
        // Storage an allocator has just returned, typed for what is built
        // in it, is not the object read as another type.
        if (auto call = c.getSrc().getDefiningOp<cir::CallOp>(); call && isAllocator(lookupCallee(call))) continue;
        if (typedAsObject(from) || (program(c, f) && pointsToObject(c.getSrc()))) {
            if (isByte(to)) {
                if (!wholeBytes(c.getResult(), 0)) return where(f) + " reads a value that may point to it as bytes";
            } else if (!allowed(to)) {
                return where(f) + " makes a value that may point to it a pointer to " + typeName(to);
            }
        }
        auto to1 = dyn_cast<cir::PointerType>(to);
        auto from1 = from ? dyn_cast<cir::PointerType>(from) : cir::PointerType();
        if (to1 && !allowed(to1.getPointee()) &&
            ((from1 && typedAsObject(from1.getPointee())) || (program(c, f) && slotHoldsObject(c.getSrc()))))
            return where(f) + " reads a pointer that may point to it as a pointer to " + typeName(to1.getPointee());
    }
    for (auto &[gm, f] : unionSteps) {
        auto r = dyn_cast<cir::PointerType>(gm.getResult().getType());
        auto inner = r ? dyn_cast<cir::PointerType>(r.getPointee()) : cir::PointerType();
        if (inner && !allowed(inner.getPointee()) && program(gm, f) && slotHoldsObject(gm.getResult()))
            return where(f) + " reads a pointer that may point to it through a member of a union, as a pointer to " +
                   typeName(inner.getPointee());
    }
    for (auto &[dst, src, f, op] : copies) {
        auto d = dyn_cast<cir::PointerType>(traceToLocalRoot(dst).getType());
        auto inner = d ? dyn_cast<cir::PointerType>(d.getPointee()) : cir::PointerType();
        if (inner && !allowed(inner.getPointee()) && program(op, f) && slotHoldsObject(src))
            return where(f) + " copies a pointer that may point to it into a pointer to " + typeName(inner.getPointee());
    }
    return std::nullopt;
}

bool PointsTo::Builder::storesDeclared(cir::FuncOp ctor) {
    auto [it, fresh] = storesDeclaredTable.try_emplace(ctor, false);
    if (!fresh) return it->second;
    // Exact: the vtables the constructor's own body stores (an address
    // point names its global); one that stores the address of a VTT's
    // slot is taken to store a declared one. Only constructors with a
    // body are recorded (completeAt): a call of one with no body hands
    // its object to the outside, which decides the call without this.
    bool declared = false;
    ctor.getBody().walk([&](Operation *op) {
        if (auto vt = dyn_cast<cir::VTableAddrPointOp>(op)) {
            auto g = symbolIn<cir::GlobalOp>(module, vt.getName());
            if (!g || g.isDeclaration()) declared = true;
        } else if (isa<cir::VTTAddrPointOp>(op)) {
            declared = true;
        }
    });
    return storesDeclaredTable[ctor] = declared;
}

void PointsTo::Builder::printVerdict(llvm::raw_ostream &os, const std::string &cls) {
    std::function<bool(Type, unsigned)> holds = [&](Type t, unsigned depth) {
        if (!t || depth > 24) return false;
        if (auto r = dyn_cast<cir::RecordType>(t)) {
            if (r.getName() && recordName(r).find(cls) != std::string::npos) return true;
            if (r.isIncomplete()) return false;
            for (Type m : r.getMembers())
                if (holds(m, depth + 1)) return true;
            return false;
        }
        if (auto a = dyn_cast<cir::ArrayType>(t)) return holds(a.getElementType(), depth + 1);
        return false;
    };
    const LocSet &named = s.pointsTo(outside);
    unsigned long objects = 0;
    std::vector<std::string> escaped;
    for (auto &[o, t] : types) {
        if (!holds(t, 0)) continue;
        ++objects;
        for (auto &[off, l] : s.fieldsOf(o))
            if (named.test(l)) {
                escaped.push_back(s.nameOf(o));
                break;
            }
    }
    llvm::sort(escaped);
    os << "points-to: verdict " << cls << ": " << objects << " objects, " << escaped.size() << " named by the outside";
    if (named.test(s.anything)) os << ", and the outside may name anything";
    for (size_t i = 0; i < escaped.size() && i < 8; ++i) os << (i ? ", " : ": ") << escaped[i];
    os << "\n";
    for (auto &[o, t] : types)
        if (holds(t, 0) && s.isCollapsed(o)) {
            os << "points-to: verdict " << cls << ": " << s.nameOf(o) << " collapsed by " << s.collapsedBy(o);
            if (unsigned at = s.collapseSite(o); at < sites.size()) {
                Operation *op = sites[at];
                os << ", at " << op->getName().getStringRef() << " in "
                   << pretty(op->getParentOfType<cir::FuncOp>() ? op->getParentOfType<cir::FuncOp>().getSymName() : "");
                Location loc = op->getLoc();
                while (auto fl = dyn_cast<FusedLoc>(loc)) {
                    if (fl.getLocations().empty()) break;
                    loc = fl.getLocations().front();
                }
                if (auto fl = dyn_cast<FileLineColLoc>(loc))
                    os << " (" << llvm::sys::path::filename(fl.getFilename().getValue()) << ":" << fl.getLine() << ")";
            }
            os << "\n";
        }
}

// What the analysis did for one query, for choosing the next precision
// change (`explain` of the lifting passes): the work, what the outside held
// when it was widened and why, what collapsed the objects, and where the
// sets that hold "anything" are. Decides nothing.
void PointsTo::Builder::explain(llvm::raw_ostream &os) {
    const Stats st = s.stats();
    os << "points-to: explain steps " << st.applied + st.propagated + st.scanned << " (applied " << st.applied
       << ", propagated " << st.propagated << ", scanned " << st.scanned << "), nodes " << st.nodes << ", locations " << st.locations << ", widened " << st.widened
       << ", holding anything " << st.anywhere << ", collapsed " << st.collapsed << ", stopped " << s.stopped()
       << ", budget spent " << s.budgetSpent() << "\n";
    // An object's family: its class, or its name without its number.
    auto family = [&](Object o) -> std::string {
        if (auto it = types.find(o); it != types.end())
            if (auto r = dyn_cast<cir::RecordType>(it->second); r && r.getName())
                return "class " + squashSpaces(recordName(r));
        std::string n = s.nameOf(o);
        if (size_t h = n.rfind('#'); h != std::string::npos) n.resize(h);
        return n;
    };
    auto top = [&](llvm::StringMap<unsigned long> &m, StringRef what, size_t k) {
        std::vector<std::pair<unsigned long, std::string>> v;
        for (auto &e : m) v.push_back({e.getValue(), e.getKey().str()});
        llvm::sort(v, [](auto &a, auto &b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        for (size_t i = 0; i < v.size() && i < k; ++i) os << "points-to: explain " << what << " " << v[i].first << " " << v[i].second << "\n";
    };
    auto describe = [&](Node n) -> std::string {
        n = s.representative(n);
        for (auto &[v, m] : values)
            if (s.representative(m) == n) {
                if (Operation *d = v.getDefiningOp()) return where(d);
                if (auto f = v.getParentRegion()->getParentOfType<cir::FuncOp>()) return "a parameter of " + where(f);
            }
        for (Loc l = 0; l < st.locations; ++l)
            if (s.representative(s.contents(l)) == n) return "the contents of " + locationName(l);
        for (auto &[op, m] : rets)
            if (s.representative(m) == n) return "the result of " + where(cast<cir::FuncOp>(op));
        for (auto &[m, why] : takenWhy)
            if (s.representative(m) == n) return "taken: " + why;
        return "node " + std::to_string(n);
    };
    os << "points-to: explain sizes";
    for (auto &[what, n] : s.sizes()) os << ", " << what << " " << n;
    os << "\n";
    if (s.firstWidened() != kNone) os << "points-to: explain the bound first widened " << describe(s.firstWidened()) << "\n";
    const Solver::StopWiden &sw = s.stopWidened();
    if (!sw.held.empty() || sw.from != kNone) {
        os << "points-to: explain the outside was widened " << (sw.byBound ? "by the bound" : "by \"anything\" from ")
           << (sw.from != kNone ? describe(sw.from) : std::string()) << ", holding " << sw.held.count() << " locations\n";
        llvm::StringMap<unsigned long> held;
        for (Loc l : sw.held) ++held[l == s.anything ? std::string("anything") : family(s.objectOf(l))];
        top(held, "outside held", 40);
    }
    llvm::StringMap<unsigned long> collapses;
    unsigned long vtables = 0;
    for (Object o = 0; o < st.objects; ++o) {
        if (!s.isCollapsed(o)) continue;
        if (moduleVtables.contains(o) || declaredTables.contains(o)) ++vtables;
        std::string why = s.collapsedBy(o);
        if (unsigned at = s.collapseSite(o); at < sites.size())
            if (auto f = sites[at]->getParentOfType<cir::FuncOp>()) why += " in " + pretty(f.getSymName());
        ++collapses[why];
    }
    os << "points-to: explain collapsed vtables " << vtables << "\n";
    top(collapses, "collapsed by", 30);
    llvm::StringMap<unsigned long> wide;
    for (auto &[v, n] : values)
        if (s.pointsTo(n).test(s.anything)) {
            Operation *d = v.getDefiningOp();
            auto f = d ? d->getParentOfType<cir::FuncOp>() : v.getParentRegion()->getParentOfType<cir::FuncOp>();
            ++wide[f ? pretty(f.getSymName()) : std::string("?")];
        }
    top(wide, "values holding anything in", 20);
    // Where the large sets are: the representative nodes by size, the
    // functions whose values hold the most, and what the largest hold.
    unsigned long big[4] = {0, 0, 0, 0};
    for (Node n = 0; n < st.nodes; ++n) {
        if (s.representative(n) != n) continue;
        const unsigned c = s.pointsTo(n).count();
        big[0] += c >= 10;
        big[1] += c >= 100;
        big[2] += c >= 1000;
        big[3] += c;
    }
    os << "points-to: explain sets of 10 or more " << big[0] << ", of 100 or more " << big[1] << ", of 1000 or more "
       << big[2] << ", locations held in all " << big[3] << "\n";
    llvm::StringMap<unsigned long> held;
    std::vector<std::pair<unsigned, Value>> largest;
    llvm::DenseSet<Node> seenRep;
    for (auto &[v, n] : values) {
        const unsigned c = s.pointsTo(n).count();
        Operation *d = v.getDefiningOp();
        auto f = d ? d->getParentOfType<cir::FuncOp>() : v.getParentRegion()->getParentOfType<cir::FuncOp>();
        held[f ? pretty(f.getSymName()) : std::string("?")] += c;
        if (c >= 100 && seenRep.insert(s.representative(n)).second) largest.push_back({c, v});
    }
    top(held, "locations held by the values of", 25);
    llvm::sort(largest, [](auto &a, auto &b) { return a.first > b.first; });
    for (size_t i = 0; i < largest.size() && i < 6; ++i) {
        Value v = largest[i].second;
        os << "points-to: explain large set " << largest[i].first << " at "
           << (v.getDefiningOp() ? where(v.getDefiningOp()) : std::string("a parameter")) << "\n";
        llvm::StringMap<unsigned long> in;
        for (Loc l : s.pointsTo(node(v))) ++in[l == s.anything ? std::string("anything") : family(s.objectOf(l))];
        top(in, "  holding", 8);
    }
}

std::string PointsTo::Builder::locationName(Loc l) {
    if (l == s.anything) return "anything";
    const Object o = s.objectOf(l);
    if (o == madeObject || o == abiObject || o == runtimeObject) return s.nameOf(o);
    std::string n = s.nameOf(o);
    if (s.isCollapsed(s.objectOf(l))) return n + " (collapsed)";
    if (uint64_t off = s.offsetOf(l)) n += "+" + std::to_string(off);
    return n;
}

void PointsTo::Builder::print(llvm::raw_ostream &os) {
    for (Object o : printed)
        for (auto &[off, l] : s.fieldsOf(o)) {
            if (s.isCollapsed(o) && l != s.firstLocation(o)) continue;
            const LocSet &p = s.pointsTo(s.contents(l));
            if (p.empty()) continue;
            std::vector<std::string> names;
            for (Loc x : p) names.push_back(locationName(x));
            llvm::sort(names);
            os << "points-to: " << locationName(l) << " -> {" << llvm::join(names, ", ") << "}\n";
        }
    std::vector<std::string> named;
    for (Loc x : s.pointsTo(outside)) named.push_back(locationName(x));
    llvm::sort(named);
    named.erase(std::unique(named.begin(), named.end()), named.end());
    os << "points-to: the outside names {" << llvm::join(named, ", ") << "}\n";
    for (auto &[name, n] : unmodelled) os << "points-to: not modelled " << name << " x" << n << "\n";
    for (const std::string &cls : verdictClasses) printVerdict(os, cls);
    const Stats st = s.stats();
    os << "points-to: stats nodes " << st.nodes << " objects " << st.objects << " locations " << st.locations
       << " constraints " << st.constraints << " merged " << st.merged << " cycle-searches " << st.cycleSearches
       << " widened " << st.widened << " anything " << st.anywhere << " collapsed " << st.collapsed << " out-of-bounds " << st.outOfBounds
       << " unknown-calls " << unknownCalls << " not-modelled " << unmodelledCount() << " outside-anything "
       << (outsideAnything ? 1 : 0) << " int-to-ptr " << intToPtr << " exposed " << exposedObjects() << " applied "
       << st.applied << " propagated " << st.propagated << " held " << s.heldCount() << "\n";
}

EscapeResult PointsTo::closedWorld(ModuleOp module, const EscapeQuery &q, const ClosedWorld *world) {
    Options o;
    if (world) o.workBudget = world->workBudget();
    Builder b(module, o, world);
    b.query = &q;
    b.stopEarly = true;
    b.build();
    EscapeResult r = b.answer();
    if (world && world->explain()) b.explain(llvm::errs());
    return r;
}

namespace mlir::wtc {
EscapeResult escapes(ModuleOp module, const EscapeQuery &q, const ClosedWorld *world) {
    return PointsTo::closedWorld(module, q, world);
}
}  // namespace mlir::wtc

std::optional<std::string> PointsTo::Builder::namedReason(const ObjectGroup &group) {
    if (s.budgetSpent())
        return "the points-to analysis spent its work budget of " + std::to_string(s.settings().workBudget) + " steps";
    const LocSet &named = s.pointsTo(outside);
    if (s.stopped() || (named.test(s.anything) && !wholeProgram))
        return std::string("code outside it may name anything");
    llvm::DenseSet<Object> objects;
    bool anything = false, comesBack = false;
    auto add = [&](Node n) {
        for (Loc l : s.pointsTo(n)) {
            if (l == s.anything) anything = true;
            else if (isMade(l)) comesBack = true;
            // A queue the outside made is no queue of this module's: the
            // walk of the threads answers for a handle that may be one.
            // Nor is a stand-in, which a handle in the runtime's own code
            // points to.
            else if (!standInObjects.contains(s.objectOf(l))) objects.insert(s.objectOf(l));
        }
    };
    for (Operation *site : group.sites) {
        if (auto g = dyn_cast<cir::GlobalOp>(site)) objects.insert(globalObject(g.getSymName()));
        else if (auto a = allocas.find(site); a != allocas.end()) objects.insert(a->second);
        else if (auto h = heaps.find(site); h != heaps.end()) objects.insert(h->second);
        else if (site->getNumResults() && nodeOf(site->getResult(0)) != kNone) add(nodeOf(site->getResult(0)));
        else return "the analysis does not know the object " + where(site) + " makes";
    }
    for (Value v : group.handles)
        if (const Node n = nodeOf(v); n != kNone) add(n);
    if (anything) return std::string("a handle of it may point to anything");
    // No object to ask about is no proof: the sets lost it.
    if (objects.empty()) return std::string("the analysis does not know the object its handles point to");
    if (wholeProgram && comesBack) return std::string("a handle of it may come back from a library that was given one");
    if (wholeProgram) return std::nullopt;
    for (Object o : objects)
        for (auto &[off, l] : s.fieldsOf(o))
            if (named.test(l)) {
                if (auto why = programCause(o)) return why;
                return cause(l).value_or("code outside it may name " + locationName(l));
            }
    return std::nullopt;
}

bool PointsTo::Builder::holdsOnly(Value at, llvm::ArrayRef<Value> stored, llvm::ArrayRef<Attribute> constants) {
    if (s.budgetSpent() || s.stopped()) return false;
    const Node address = nodeOf(at);
    if (address == kNone) return false;
    LocSet known;
    for (Value v : stored)
        if (const Node n = nodeOf(v); n != kNone) known |= s.pointsTo(n);
    for (Attribute a : constants) flatten(a, Type(), 0, [&](uint64_t, Loc l) { known.set(l); });
    if (known.test(s.anything)) return false;
    // An object that collapsed after a value was stored has two locations
    // for one place.
    auto isKnown = [&](Loc l) {
        if (known.test(l)) return true;
        const Object o = s.objectOf(l);
        if (s.isCollapsed(o))
            for (Loc k : known)
                if (s.objectOf(k) == o) return true;
        return false;
    };
    for (Loc l : s.pointsTo(address)) {
        if (l == s.anything) return false;
        for (Loc held : s.holds(l)) {
            if (held == s.anything) return false;
            if (!isMade(held) && held != abi && !functionOf.count(s.objectOf(held)) && !isKnown(held)) return false;
        }
    }
    return true;
}

PointsTo::PointsTo(std::unique_ptr<Builder> solved) : builder(std::move(solved)) {}

PointsTo::CallTargets PointsTo::Builder::calledOnlyHere() {
    CallTargets out;
    const LocSet &named = s.pointsTo(outside);
    if (s.stopped() || s.budgetSpent() || named.test(s.anything)) return out;
    // A call through a pointer the sets lost may be a call of anything.
    bool lost = false;
    module.walk([&](cir::CIRCallOpInterface c) {
        if (c.isIndirect()) lost |= s.pointsTo(node(c.getIndirectCall())).test(s.anything);
    });
    if (lost) return out;
    llvm::DenseSet<Operation *> elsewhere;
    llvm::MapVector<Operation *, llvm::SmallVector<Operation *, 2>> sites;
    for (auto [site, fn] : linked) {
        // Any other is a library's: pthread_create, atexit, a model's.
        auto call = dyn_cast<cir::CallOp>(site);
        if (call && call.isIndirect()) sites[fn].push_back(site);
        else elsewhere.insert(fn);
    }
    for (auto &[fn, calls] : sites) {
        auto f = cast<cir::FuncOp>(fn);
        auto it = functions.find(fn);
        if (f.getBody().empty() || elsewhere.contains(fn) || exposedFunctions.contains(fn) || it == functions.end())
            continue;
        const Loc at = s.firstLocation(it->second);
        if (at == kNone || named.test(at)) continue;
        for (Operation *c : calls) out[c].push_back(fn);
    }
    return out;
}

PointsTo::CallTargets PointsTo::calledOnlyHere() { return builder->calledOnlyHere(); }
std::unique_ptr<PointsTo> PointsTo::forTopology(ModuleOp module, const ClosedWorld &world, bool wholeProgram) {
    Options o;
    o.workBudget = world.workBudget();
    o.typeFilters = false;
    auto b = std::make_unique<Builder>(module, o, &world);
    b->topologyQuery = true;
    b->wholeProgram = wholeProgram;
    b->stopEarly = !wholeProgram;
    b->build();
    if (world.explain()) b->explain(llvm::errs());
    return std::unique_ptr<PointsTo>(new PointsTo(std::move(b)));
}

std::optional<std::string> PointsTo::named(const ObjectGroup &group) { return builder->namedReason(group); }
bool PointsTo::holdsOnly(Value at, llvm::ArrayRef<Value> stored, llvm::ArrayRef<Attribute> constants) {
    return builder->holdsOnly(at, stored, constants);
}

PointsTo::PointsTo(ModuleOp module, Options options, const ClosedWorld *world, std::vector<std::string> verdict)
    : builder(std::make_unique<Builder>(module, options, world)) {
    builder->verdictClasses = std::move(verdict);
    builder->build();
}
PointsTo::~PointsTo() = default;
Node PointsTo::nodeOf(Value v) const { return builder->nodeOf(v); }
Solver &PointsTo::solver() { return builder->s; }
Node PointsTo::outside() const { return builder->outside; }
Loc PointsTo::outsideValues() const { return builder->made; }
void PointsTo::print(llvm::raw_ostream &os) { builder->print(os); }

namespace {

// Prints what every alloca's and global's locations may point to, for the
// tests (PointsTo.h); decides nothing.
class PointsToPass : public PassWrapper<PointsToPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(PointsToPass)
    PointsToPass() = default;
    PointsToPass(const PointsToPass &other) : PassWrapper(other) {}
    StringRef getArgument() const final { return "wtc-points-to"; }
    StringRef getDescription() const final {
        return "Print the points-to sets of every alloca's and global's locations (inclusion-based, "
               "field-sensitive), and the solver's counts";
    }
    Option<unsigned> maxSetSize{*this, "max-set-size", llvm::cl::init(4096),
                                llvm::cl::desc("Widen a larger points-to set to \"anything\" (0: no bound)")};
    Option<std::string> namedElsewhere{
        *this, "named-elsewhere", llvm::cl::init(""),
        llvm::cl::desc("A file listing the symbols the files linked with the module define or reference")};
    Option<std::string> definedElsewhere{
        *this, "defined-elsewhere", llvm::cl::init(""),
        llvm::cl::desc("A file listing the symbols the files linked with the module define")};
    Option<bool> typeFilters{*this, "type-filters", llvm::cl::init(true),
                             llvm::cl::desc("Filter the objects of member calls and member steps by class (C++)")};
    ListOption<std::string> verdict{*this, "verdict",
                                    llvm::cl::desc("Say whether the outside names an object holding a class whose "
                                                   "name contains one of these")};
    void runOnOperation() override {
        ClosedWorld world;
        if (failed(world.init(getOperation(), ClosedWorldOptions{false, namedElsewhere, definedElsewhere})))
            return signalPassFailure();
        Options o;
        o.maxSetSize = maxSetSize;
        o.typeFilters = typeFilters;
        PointsTo pt(getOperation(), o, &world, {verdict.begin(), verdict.end()});
        pt.print(llvm::outs());
    }
};

}  // namespace

namespace mlir::wtc {
void registerWTCPointsToPass() { PassRegistration<PointsToPass>(); }
}  // namespace mlir::wtc
