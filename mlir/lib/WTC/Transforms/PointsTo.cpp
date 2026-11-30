#include "WTC/Transforms/PointsTo.h"
#include "WTC/Transforms/ClosedWorld.h"
#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/LiftNames.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"

#include <map>

using namespace mlir;
using namespace mlir::wtc;
using namespace mlir::wtc::pointsto;

class PointsTo::Builder {
public:
    Builder(ModuleOp module, Options o, const ClosedWorld *world) : module(module), dl(module), s(o), world(world) {}

    void build();
    Node nodeOf(Value v) const {
        auto it = values.find(v);
        return it == values.end() ? kNone : it->second;
    }
    void print(llvm::raw_ostream &os);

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

    Node madeValues();
    Node runtime();
    Node threads();
    bool definedElsewhere(StringRef sym) const { return world && world->defines(sym); }
    bool isRuntime(cir::FuncOp g) { return !definedElsewhere(g.getSymName()) && runtimeFiles.contains(g); }
    // The outside can name the object (all of it: a pointer to its first
    // byte reaches every byte).
    void root(Object o) { s.addressOf(outside, s.firstLocation(o)); }
    void expose(Loc l);
    void exposeFunction(cir::FuncOp g);
    // A call of code the pass does not see.
    void unknown(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results);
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

bool PointsTo::Builder::spread(cir::ArrayType a, bool vtable) {
    if (vtable) return true;
    auto e = dyn_cast<cir::IntType>(a.getElementType());
    return e && e.getWidth() == 8 && sizeOf(a) <= kSpreadBytes;
}

void PointsTo::Builder::fieldsOf(Type t, uint64_t base, bool vtable, std::vector<uint64_t> &out, unsigned depth) {
    if (depth > 32) return;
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
    // A union's members overlap, laid out each its own way: its bytes are
    // one location.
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
    const uint64_t size = sizeOf(t);
    if (!size) return s.addOpaqueObject(std::move(name));
    std::vector<uint64_t> fields;
    fieldsOf(t, 0, vtable, fields);
    const Object o = s.addObject(fields, size, std::move(name), layoutOf(t, vtable));
    types[o] = t;
    return o;
}

Object PointsTo::Builder::heapObject(Type t, std::string name) {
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
    auto g = module.lookupSymbol<cir::GlobalOp>(sym);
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
    if (auto f = module.lookupSymbol<cir::FuncOp>(sym)) return s.firstLocation(functionObject(f));
    const Object o = globalObject(sym);
    auto g = module.lookupSymbol<cir::GlobalOp>(sym);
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
    if ((section && section.getValue() != "llvm.metadata") || sym == "llvm.used" || sym == "llvm.compiler.used")
        root(o);
    // The C++ ABI's data, a vtable, a type_info and its name, a VTT, only
    // declared here, is a read-only table of the library's functions and
    // data: no root, and what it holds is the library's.
    const bool abiData =
        sym.starts_with("_ZTV") || sym.starts_with("_ZTI") || sym.starts_with("_ZTS") || sym.starts_with("_ZTT");
    if (!g.isDeclaration() && (sym.starts_with("_ZTV") || sym.starts_with("_ZTC"))) moduleVtables.insert(o);
    if (g.isDeclaration() && abiData) {
        readOnly.insert(o);
        for (auto &[off, l] : s.fieldsOf(o)) s.addressOf(s.contents(l), abi);
    } else if (g.isDeclaration() || (!cir::isLocalLinkage(g.getLinkage()) && world && world->names(sym))) {
        root(o);
    }
    // Nobody writes into a constant (a string literal, a vtable defined
    // here).
    if (g.getConstant() && !g.isDeclaration()) readOnly.insert(o);
}

void PointsTo::Builder::link(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results) {
    Block &entry = g.getBody().front();
    for (auto [i, a] : llvm::enumerate(args))
        s.copy(a, i < entry.getNumArguments() ? node(entry.getArgument(i)) : vararg(g));
    for (Node r : results) s.copy(ret(g), r);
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
    // The outside reads it, and may write into it anything it makes.
    s.copy(s.contents(l), outside);
    if (!readOnly.contains(o)) s.addressOf(s.contents(l), made);
    // A pointer into an allocation reaches all of it: a base class's to the
    // derived object by a static_cast ([expr.static.cast]), a member's to
    // the struct that holds it (container_of).
    llvm::SmallVector<Loc, 8> all;
    for (auto &[off, m] : s.fieldsOf(o)) all.push_back(m);
    for (Loc m : all)
        if (m != l) s.addressOf(outside, m);
}

void PointsTo::Builder::exposeFunction(cir::FuncOp g) {
    if (!g || !exposedFunctions.insert(g).second) return;
    // The outside may call it with what it makes, and names what it
    // returns. A function with no body here is the outside's own.
    if (isRuntime(g)) {
        s.addressOf(runtime(), made);
        s.copy(runtime(), outside);
        return;
    }
    if (g.getBody().empty()) return;
    for (BlockArgument a : g.getBody().front().getArguments()) s.addressOf(node(a), made);
    s.addressOf(vararg(g), made);
    s.copy(ret(g), outside);
}

void PointsTo::Builder::unknown(llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results) {
    ++unknownCalls;
    for (Node a : args) s.copy(a, outside);
    for (Node r : results) s.addressOf(r, made);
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
    if (!g.getBody().empty()) {
        link(g, args, results);
        // A function a linked file defines too (a weak or inline one): the
        // link may bind the call to that file's copy.
        if (definedElsewhere(g.getSymName())) unknown(args, results);
        return;
    }
    library(g, args, results, site, f);
}

void PointsTo::Builder::callSymbol(StringRef sym, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results,
                                   Operation *site, cir::FuncOp f) {
    cir::FuncOp g = throughAliases(module, module.lookupSymbol<cir::FuncOp>(sym));
    if (!g) return unknown(args, results);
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
        if (l == s.anything || l == made || l == abi) return s.addressOf(dst, l);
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
    if (definedElsewhere(sym)) return unknown(args, results);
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
        s.stride(p, at, true);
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
        if (!isAllocator(g) && sym != "__cxa_allocate_exception") root(o);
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
            s.stride(args[0], end, true);
            s.store(args[1], end);
        }
        [[fallthrough]];
    case Lib::FromString:
        if (!args.empty())
            for (Node r : results) s.loadRange(args[0], r, 0);
        return;
    case Lib::PutValue:
        if (m.arg < args.size()) s.copy(args[m.arg], outside);
        return;
    case Lib::Insert:
        // The stream, then what it writes: the value and its memory.
        if (args.size() >= 2) {
            s.copy(args[1], outside);
            s.loadRange(args[1], outside, 0);
        }
        if (!args.empty())
            for (Node r : results) s.copy(args[0], r);
        return;
    case Lib::Structure: {
        // Links its arguments' memory into each other, at this call only.
        const Node linkedHere = s.addNode();
        for (Node a : args) {
            s.copy(a, linkedHere);
            s.loadRange(a, linkedHere, 0);
        }
        for (Node a : args) s.storeRange(a, linkedHere, 0);
        for (Node r : results) s.copy(linkedHere, r);
        return;
    }
    case Lib::Print: {
        if (sym == "vprintf") {
            // A va_list: the values, and the memory they point to.
            if (args.size() >= 2) {
                const Node values = s.addNode();
                s.loadRange(args[1], values, 0);
                s.copy(values, outside);
                s.loadRange(values, outside, 0);
            }
            return;
        }
        auto cv = conv(m.arg);
        for (unsigned i = m.arg + 1, k = 0; i < args.size(); ++i, ++k) {
            const char what = cv && k < cv->size() ? (*cv)[k] : 'x';
            if (what == 's' || what == 'x') s.loadRange(args[i], outside, 0);
            if (what == 'v' || what == 'x') s.copy(args[i], outside);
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
        if (m.arg < args.size()) s.loadRange(args[m.arg], outside, len);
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
        if (m.hasArg && m.arg < args.size()) cbArgs.push_back(args[m.arg]);
        llvm::SmallVector<Node, 1> cbResults;
        if (sym == "pthread_create") cbResults.push_back(threads());
        s.onLocation(args[m.fn], [this, site, cbArgs, cbResults](Loc l) {
            auto it = l == s.anything || l == made || l == abi ? functionOf.end() : functionOf.find(s.objectOf(l));
            if (it == functionOf.end()) {
                // A function the pass does not see; data calls nothing.
                if (l == s.anything || l == made || l == abi) unknown(cbArgs, cbResults);
                return;
            }
            auto fn = cast<cir::FuncOp>(it->second);
            if (!linked.insert({site, fn}).second) return;
            if (isRuntime(fn)) return runtimeCall(cbArgs, cbResults);
            if (fn.getBody().empty()) return unknown(cbArgs, cbResults);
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
        for (cir::FuncOp run : module.getOps<cir::FuncOp>()) {
            if (run.getBody().empty() || run.getNumArguments() == 0) continue;
            Name n = nameOf(run.getSymName());
            if (n.base != "_M_run" || !StringRef(n.context).starts_with("std::thread::_State_impl<")) continue;
            link(run, {state}, {});
            any = true;
        }
        if (any) return;
        break;
    }
    case Lib::Unknown:
        break;
    }
    unknown(args, results);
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
            if (l == s.anything || l == made) {
                // A function of the outside's, or any.
                if (l == s.anything)
                    for (Node r : results) s.addressOf(r, s.anything);
                if (unknownSites.insert(op).second) unknown(args, results);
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
            if (!linked.insert({op, fn}).second) return;
            callFunction(fn, args, results, op, f);
        });
        return;
    }
    cir::FuncOp g;
    if (auto cc = dyn_cast<cir::CallOp>(c.getOperation())) g = lookupCallee(cc);
    else if (auto sym = llvm::dyn_cast_if_present<SymbolRefAttr>(c.getCallableForCallee()))
        g = module.lookupSymbol<cir::FuncOp>(sym.getLeafReference());
    // An alias calls its aliasee, unless the link may replace it.
    g = throughAliases(module, g);
    if (!g) return unknown(args, results);
    callFunction(g, args, results, c, f);
}

void PointsTo::Builder::visit(Operation *op, cir::FuncOp f) {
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
    // Operations that read or write no address through what they are
    // handed, and make none.
    if (isa<cir::CmpOp, cir::LifetimeStartOp, cir::LifetimeEndOp, cir::ConditionOp, cir::MemSetOp, cir::PtrDiffOp,
            cir::VAEndOp, cir::PrefetchOp, cir::ClearCacheOp, cir::ClearPaddingOp, cir::AtomicClearOp,
            cir::AtomicTestAndSetOp, cir::AtomicFenceOp, cir::StackSaveOp, cir::StackRestoreOp, cir::ObjSizeOp,
            cir::IsConstantOp, cir::AssumeOp, cir::EhTypeIdOp, cir::VecCmpOp>(op))
        return;
    // Operations that pass on what their operands hold: a pointer
    // laundered or frozen, a member pointer adjusted, a vector's lanes.
    if (isa<cir::LaunderOp, cir::FreezeOp, cir::ExpectOp, cir::BaseDataMemberOp, cir::DerivedDataMemberOp,
            cir::BaseMethodOp, cir::DerivedMethodOp, cir::ComplexRealPtrOp, cir::ComplexImagPtrOp, cir::VecCreateOp,
            cir::VecInsertOp, cir::VecExtractOp, cir::VecShuffleOp, cir::VecShuffleDynamicOp, cir::VecSplatOp,
            cir::VecTernaryOp>(op)) {
        for (Value r : op->getResults())
            for (Value v : op->getOperands()) s.copy(N(v), N(r));
        return;
    }
    if (auto mc = dyn_cast<cir::MemChrOp>(op)) {
        // Any byte of its argument.
        s.copy(N(mc.getSrc()), result());
        return s.stride(N(mc.getSrc()), result(), true);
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
            s.loadRange(vptr, callee, 0);
        }
        // The object adjusted to the class of the member function: a base
        // subobject of it, any one.
        dynamicCast(obj, N(gm.getAdjustedThis()), Type());
        return;
    }
    // Exceptions: what is thrown, and what a resumed unwind carries, may
    // be caught by another file's code; what is caught may come from it.
    if (isa<cir::ThrowOp, cir::TryThrowOp>(op)) {
        for (Value v : op->getOperands()) s.copy(N(v), outside);
        // The runtime destroys the exception with its destructor.
        if (auto d = op->getAttrOfType<FlatSymbolRefAttr>("dtor"))
            exposeFunction(throughAliases(module, module.lookupSymbol<cir::FuncOp>(d.getValue())));
        return;
    }
    if (isa<cir::ResumeOp, cir::ResumeFlatOp>(op)) {
        for (Value v : op->getOperands()) s.copy(N(v), outside);
        return;
    }
    if (isa<cir::BeginCatchOp, cir::CatchParamOp, cir::EhInflightOp>(op)) {
        for (Value r : op->getResults()) s.addressOf(N(r), made);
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
        auto g = module.lookupSymbol<cir::GlobalOp>(vt.getName());
        auto r = g ? dyn_cast<cir::RecordType>(g.getSymType()) : cir::RecordType();
        auto ap = vt.getAddressPoint();
        int64_t off = int64_t(ap.getOffset()) * 8;
        if (r && !r.isIncomplete() && unsigned(ap.getIndex()) < r.getNumElements()) off += memberOffset(r, ap.getIndex());
        Loc l = s.location(o, off);
        if (l == kNone) l = s.firstLocation(o);
        return s.addressOf(result(), l);
    }
    if (auto c = dyn_cast<cir::CastOp>(op)) {
        switch (c.getKind()) {
        case cir::CastKind::ptr_to_bool:
        case cir::CastKind::int_to_bool:
        case cir::CastKind::float_to_bool:
            return;
        case cir::CastKind::int_to_ptr:
            // Any byte of what the integer was made from, and, since an
            // integer may also hold a value the sets do not follow (one
            // parsed from text, mixed with a known address by a select or
            // by arithmetic), any byte of any object whose address the
            // module converts to an integer.
            ++intToPtr;
            s.fieldAnywhere(exposedNode(), result());
            return s.fieldAnywhere(N(c.getSrc()), result());
        case cir::CastKind::ptr_to_int:
            s.copy(N(c.getSrc()), exposedNode());
            return s.copy(N(c.getSrc()), result());
        default:
            return s.copy(N(c.getSrc()), result());
        }
    }
    if (auto ld = dyn_cast<cir::LoadOp>(op)) {
        if (isRecord(ld.getType()))
            return s.copyBytes(temporary(op, ld.getType()), N(ld.getAddr()), sizeOf(ld.getType()));
        return s.load(N(ld.getAddr()), result());
    }
    if (auto st = dyn_cast<cir::StoreOp>(op)) {
        if (isRecord(st.getValue().getType()))
            return s.copyBytes(N(st.getAddr()), N(st.getValue()), sizeOf(st.getValue().getType()));
        return s.store(N(st.getAddr()), N(st.getValue()));
    }
    if (auto cp = dyn_cast<cir::CopyOp>(op))
        return s.copyBytes(N(cp.getDst()), N(cp.getSrc()), sizeOf(cp.getDst().getType().getPointee()));
    if (isa<cir::MemCpyOp, cir::MemMoveOp>(op) && op->getNumOperands() >= 2) {
        uint64_t len = 0;
        if (op->getNumOperands() >= 3)
            if (auto k = op->getOperand(2).getDefiningOp<cir::ConstantOp>())
                if (auto ia = dyn_cast<cir::IntAttr>(k.getValue())) len = ia.getUInt();
        return s.copyBytes(N(op->getOperand(0)), N(op->getOperand(1)), len);
    }
    if (auto gm = dyn_cast<cir::GetMemberOp>(op)) {
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto r = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (!r || r.isIncomplete()) return s.fieldAnywhere(N(gm.getAddr()), result());
        return s.field(N(gm.getAddr()), result(), int64_t(memberOffset(r, gm.getIndex())));
    }
    if (auto ps = dyn_cast<cir::PtrStrideOp>(op)) {
        auto pt = dyn_cast<cir::PointerType>(ps.getBase().getType());
        Type e = pt ? pt.getPointee() : Type();
        auto i = dyn_cast_or_null<cir::IntType>(e);
        // A typed pointer stays at its element (the elements are one); a
        // byte pointer may reach any byte of the object.
        const bool bytes = !e || isa<cir::VoidType>(e) || (i && i.getWidth() == 8);
        if (!bytes) s.copy(N(ps.getBase()), result());
        return s.stride(N(ps.getBase()), result(), bytes);
    }
    if (auto ge = dyn_cast<cir::GetElementOp>(op)) {
        s.copy(N(ge.getBase()), result());
        return s.stride(N(ge.getBase()), result(), false);
    }
    if (auto b = dyn_cast<cir::BaseClassAddrOp>(op))
        return s.field(N(b.getDerivedAddr()), result(), int64_t(b.getOffset().getZExtValue()));
    if (auto d = dyn_cast<cir::DerivedClassAddrOp>(op))
        return s.field(N(d.getBaseAddr()), result(), -int64_t(d.getOffset().getZExtValue()));
    if (auto vp = dyn_cast<cir::VTableGetVPtrOp>(op)) return s.copy(N(vp.getSrc()), result());
    if (auto vf = dyn_cast<cir::VTableGetVirtualFnAddrOp>(op))
        return s.field(N(vf.getVptr()), result(), int64_t(vf.getIndex()) * 8);
    if (isa<cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicCmpXchgOp>(op) && op->getNumOperands() > 0) {
        const Node p = N(op->getOperand(0));
        for (Value v : op->getOperands().drop_front()) s.store(p, N(v));
        for (Value v : op->getResults()) s.load(p, N(v));
        // An arithmetic or bitwise update of a pointer in memory (a bump
        // pointer's fetch_add) moves it as a byte pointer's stride does.
        if (isa<cir::AtomicFetchOp>(op)) {
            const Node old = s.addNode(), moved = s.addNode();
            s.load(p, old);
            s.stride(old, moved, true);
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
    // Inline assembly does what it likes with its operands and the
    // memory they reach.
    if (isa<cir::InlineAsmOp>(op)) {
        for (Value v : op->getOperands()) s.copy(N(v), outside);
        for (Value v : op->getResults()) s.addressOf(N(v), made);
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
                        s.addressOf(N(a), made);
                        makes = true;
                    }
                }
        if (!takes && !makes) return;
        ++unmodelled[op->getName().getStringRef().str()];
        for (Value v : op->getOperands())
            if (addressLike(v.getType())) s.copy(N(v), outside);
        return;
    }
    for (Value r : op->getResults())
        for (Value v : op->getOperands()) s.copy(N(v), N(r));
    if (!takes && !makes) return;
    ++unmodelled[op->getName().getStringRef().str()];
    for (Value v : op->getOperands())
        if (addressLike(v.getType())) s.copy(N(v), outside);
    for (Value r : op->getResults()) s.addressOf(N(r), made);
}

void PointsTo::Builder::build() {
    // The outside: what it can name, and what it makes, which it names
    // too; what is stored through "anything" may be stored into it.
    outside = s.addNode();
    madeObject = s.addOpaqueObject("outside", true);
    made = s.firstLocation(madeObject);
    s.onLocation(outside, [this](Loc l) { expose(l); });
    s.addressOf(outside, made);
    s.copy(s.contents(s.anything), outside);
    abiObject = s.addOpaqueObject("abi", true);
    abi = s.firstLocation(abiObject);
    readOnly.insert(abiObject);
    s.addressOf(s.contents(abi), abi);
    runtimeObject = s.addOpaqueObject("runtime", true);
    runtimeStorage = s.firstLocation(runtimeObject);
    module->walk([&](Operation *op) {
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
        if (world && !cir::isLocalLinkage(f.getLinkage()) && world->namesFunction(f))
            exposeFunction(throughAliases(module, f));
        if (f.getBody().empty() || isRuntime(f)) continue;
        // main is called by the C library, with its own values.
        if (f.getSymName() == "main")
            for (BlockArgument a : f.getBody().front().getArguments()) s.addressOf(node(a), made);
        f.getBody().walk([&](Operation *op) { visit(op, f); });
    }
    s.solve();
    // A virtual call that may reach a function of a vtable only declared
    // here goes to the module's functions only if every vptr it may read
    // holds one vtable defined here and nothing else; any other such call
    // calls code the pass does not see. A place may hold objects of
    // several classes over time ([basic.life]: storage is reused), and a
    // vptr that holds a declared vtable and a defined one is either a
    // derived object whose base's vtable was overwritten or storage reused
    // for a library class, which the sets cannot tell apart.
    auto libraryBuilt = [&](Loc vp) {
        if (vp == s.anything || vp == made) return true;
        Object table = kNone;
        for (Loc v : s.holds(vp)) {
            if (v == s.anything || v == made || v == abi) return true;
            const Object o = s.objectOf(v);
            if (!moduleVtables.contains(o) || (table != kNone && table != o)) return true;
            table = o;
        }
        return table == kNone;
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
            unknown(ac.args, ac.results);
            changed = true;
        }
        return changed;
    };
    while (abiPass()) s.solve();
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
    const Stats st = s.stats();
    os << "points-to: stats nodes " << st.nodes << " objects " << st.objects << " locations " << st.locations
       << " constraints " << st.constraints << " merged " << st.merged << " cycle-searches " << st.cycleSearches
       << " widened " << st.widened << " anything " << st.anywhere << " collapsed " << st.collapsed << " out-of-bounds " << st.outOfBounds
       << " unknown-calls " << unknownCalls << " not-modelled " << unmodelledCount() << " outside-anything "
       << (outsideAnything ? 1 : 0) << " int-to-ptr " << intToPtr << " exposed " << exposedObjects() << "\n";
}

PointsTo::PointsTo(ModuleOp module, Options options, const ClosedWorld *world)
    : builder(std::make_unique<Builder>(module, options, world)) {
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
    void runOnOperation() override {
        ClosedWorld world;
        if (failed(world.init(getOperation(), ClosedWorldOptions{false, namedElsewhere, definedElsewhere})))
            return signalPassFailure();
        Options o;
        o.maxSetSize = maxSetSize;
        PointsTo pt(getOperation(), o, &world);
        pt.print(llvm::outs());
    }
};

}  // namespace

namespace mlir::wtc {
void registerWTCPointsToPass() { PassRegistration<PointsToPass>(); }
}  // namespace mlir::wtc
