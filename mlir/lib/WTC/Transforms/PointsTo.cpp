#include "WTC/Transforms/PointsTo.h"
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
    Builder(ModuleOp module, Options o) : module(module), dl(module), s(o) {}

    void build();
    Node nodeOf(Value v) const {
        auto it = values.find(v);
        return it == values.end() ? kNone : it->second;
    }
    void print(llvm::raw_ostream &os);

    ModuleOp module;
    DataLayout dl;
    Solver s;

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
    // The scalar fields of a type, an array's first element only.
    void fieldsOf(Type t, uint64_t base, std::vector<uint64_t> &out, unsigned depth = 0);
    // The offset a byte offset of a type stands for: an array's elements
    // are its first; Solver::kNoOffset outside the type.
    int64_t normalize(Type t, int64_t off);
    Object typedObject(Type t, std::string name);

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

void PointsTo::Builder::fieldsOf(Type t, uint64_t base, std::vector<uint64_t> &out, unsigned depth) {
    if (depth > 32) return;
    if (auto a = dyn_cast<cir::ArrayType>(t)) return fieldsOf(a.getElementType(), base, out, depth + 1);
    if (auto r = dyn_cast<cir::RecordType>(t); r && !r.isIncomplete()) {
        for (unsigned i = 0; i < r.getNumElements(); ++i)
            fieldsOf(r.getElementType(i), base + memberOffset(r, i), out, depth + 1);
        return;
    }
    out.push_back(base);
}

int64_t PointsTo::Builder::normalize(Type t, int64_t off) {
    if (off < 0) return Solver::kNoOffset;
    const uint64_t size = sizeOf(t);
    if (size && uint64_t(off) >= size) return Solver::kNoOffset;
    int64_t base = 0;
    for (unsigned depth = 0; t && depth < 32; ++depth) {
        if (auto a = dyn_cast<cir::ArrayType>(t)) {
            const uint64_t es = sizeOf(a.getElementType());
            if (!es) break;
            off %= es;
            t = a.getElementType();
            continue;
        }
        auto r = dyn_cast<cir::RecordType>(t);
        if (!r || r.isIncomplete()) break;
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
        if (!found) break;  // padding, or the largest member of a union: the byte as it is
    }
    return base + off;
}

Object PointsTo::Builder::typedObject(Type t, std::string name) {
    const uint64_t size = sizeOf(t);
    if (!size) return s.addOpaqueObject(std::move(name));
    std::vector<uint64_t> fields;
    fieldsOf(t, 0, fields);
    return s.addObject(fields, size, std::move(name), [this, t](int64_t off) { return normalize(t, off); });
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
    const Object o = typedObject(g ? g.getSymType() : Type(), "@" + sym.str());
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
    const Object o = globalObject(g.getSymName());
    if (auto init = g.getInitialValue())
        flatten(*init, g.getSymType(), 0, [&](uint64_t off, Loc l) {
            Loc at = s.location(o, int64_t(off));
            if (at == kNone) {
                s.collapse(o);
                at = s.firstLocation(o);
            }
            s.addressOf(s.contents(at), l);
        });
}

void PointsTo::Builder::link(cir::FuncOp g, llvm::ArrayRef<Node> args, llvm::ArrayRef<Node> results) {
    Block &entry = g.getBody().front();
    for (auto [i, a] : llvm::enumerate(args))
        s.copy(a, i < entry.getNumArguments() ? node(entry.getArgument(i)) : vararg(g));
    for (Node r : results) s.copy(ret(g), r);
}

void PointsTo::Builder::call(cir::CIRCallOpInterface c, cir::FuncOp f) {
    llvm::SmallVector<Node, 4> args, results;
    for (unsigned i = 0; i < c.getNumArgOperands(); ++i) args.push_back(node(c.getArgOperand(i)));
    for (Value r : c->getResults()) results.push_back(node(r));
    if (c.isIndirect()) {
        Operation *op = c;
        s.onLocation(node(c.getIndirectCall()), [this, op, args, results](Loc l) {
            if (l == s.anything) {
                for (Node r : results) s.addressOf(r, s.anything);
                return;
            }
            // Data the pointer may hold calls nothing a run could reach.
            auto it = functionOf.find(s.objectOf(l));
            if (it == functionOf.end()) return;
            auto fn = cast<cir::FuncOp>(it->second);
            if (!linked.insert({op, fn}).second) return;
            if (fn.getBody().empty()) {
                for (Node r : results) s.addressOf(r, s.anything);
                return;
            }
            link(fn, args, results);
        });
        return;
    }
    cir::FuncOp g;
    if (auto cc = dyn_cast<cir::CallOp>(c.getOperation())) g = lookupCallee(cc);
    else if (auto sym = llvm::dyn_cast_if_present<SymbolRefAttr>(c.getCallableForCallee()))
        g = module.lookupSymbol<cir::FuncOp>(sym.getLeafReference());
    // An alias calls its aliasee, unless the link may replace it.
    for (unsigned hop = 0; g && g.getAliasee() && !cir::isInterposableLinkage(g.getLinkage()) && hop < 8; ++hop)
        g = module.lookupSymbol<cir::FuncOp>(g.getAliaseeAttr());
    if (g && !g.getBody().empty()) return link(g, args, results);
    if (g && isAllocator(g)) {
        auto [it, fresh] = heaps.try_emplace(c, 0);
        if (fresh)
            it->second = s.addOpaqueObject("heap@" + (f ? pretty(f.getSymName()) : std::string("init")) + "#" +
                                           std::to_string(heapsIn[f]++));
        for (Node r : results) s.addressOf(r, s.firstLocation(it->second));
        return;
    }
    for (Node r : results) s.addressOf(r, s.anything);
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
        const Node r = result();
        flatten(k.getValue(), k.getResult().getType(), 0, [&](uint64_t, Loc l) { s.addressOf(r, l); });
        return;
    }
    if (isa<cir::CmpOp, cir::LifetimeStartOp, cir::LifetimeEndOp, cir::ConditionOp, cir::MemSetOp, cir::PtrDiffOp,
            cir::VAEndOp>(op))
        return;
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
        if (isRecord(ld.getType())) return s.loadRange(N(ld.getAddr()), result(), sizeOf(ld.getType()));
        return s.load(N(ld.getAddr()), result());
    }
    if (auto st = dyn_cast<cir::StoreOp>(op)) {
        if (isRecord(st.getValue().getType()))
            return s.storeRange(N(st.getAddr()), N(st.getValue()), sizeOf(st.getValue().getType()));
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
        if (!e || isa<cir::VoidType>(e) || (i && i.getWidth() == 8)) return s.fieldAnywhere(N(ps.getBase()), result());
        return s.copy(N(ps.getBase()), result());
    }
    if (auto ge = dyn_cast<cir::GetElementOp>(op)) return s.copy(N(ge.getBase()), result());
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
        // pointer's fetch_add) leaves one to any byte of its object.
        if (isa<cir::AtomicFetchOp>(op)) {
            const Node old = s.addNode(), moved = s.addNode();
            s.load(p, old);
            s.fieldAnywhere(old, moved);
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
    if (isa<cir::VAArgOp>(op)) {
        for (Value v : op->getResults()) s.copy(vararg(f), N(v));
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
    if (auto br = dyn_cast<BranchOpInterface>(op)) {
        for (unsigned i = 0; i < op->getNumSuccessors(); ++i) {
            OperandRange ops = br.getSuccessorOperands(i).getForwardedOperands();
            for (auto [a, b] : llvm::zip(ops, op->getSuccessor(i)->getArguments())) s.copy(N(a), N(b));
        }
        return;
    }
    if (auto c = dyn_cast<cir::CIRCallOpInterface>(op)) return call(c, f);
    if (isa<cir::InlineAsmOp>(op)) {
        for (Value v : op->getResults()) s.addressOf(N(v), s.anything);
        return;
    }
    if (auto sel = dyn_cast<cir::SelectOp>(op)) {
        s.copy(N(sel.getTrueValue()), result());
        s.copy(N(sel.getFalseValue()), result());
        return;
    }
    // Anything else: its results may carry what its operands do.
    for (Value r : op->getResults())
        for (Value v : op->getOperands()) s.copy(N(v), N(r));
}

void PointsTo::Builder::build() {
    for (cir::GlobalOp g : module.getOps<cir::GlobalOp>()) global(g);
    module.walk([&](cir::GlobalOp g) {
        for (Region &r : g->getRegions()) r.walk([&](Operation *op) { visit(op, cir::FuncOp()); });
    });
    for (cir::FuncOp f : module.getOps<cir::FuncOp>())
        if (!f.getBody().empty()) f.getBody().walk([&](Operation *op) { visit(op, f); });
    s.solve();
}

std::string PointsTo::Builder::locationName(Loc l) {
    if (l == s.anything) return "anything";
    std::string n = s.nameOf(s.objectOf(l));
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
    const Stats st = s.stats();
    os << "points-to: stats nodes " << st.nodes << " objects " << st.objects << " locations " << st.locations
       << " constraints " << st.constraints << " merged " << st.merged << " cycle-searches " << st.cycleSearches
       << " widened " << st.widened << " anything " << st.anywhere << " collapsed " << st.collapsed << " out-of-bounds " << st.outOfBounds
       << " int-to-ptr " << intToPtr << " exposed " << exposedObjects() << "\n";
}

PointsTo::PointsTo(ModuleOp module, Options options) : builder(std::make_unique<Builder>(module, options)) {
    builder->build();
}
PointsTo::~PointsTo() = default;
Node PointsTo::nodeOf(Value v) const { return builder->nodeOf(v); }
Solver &PointsTo::solver() { return builder->s; }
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
    void runOnOperation() override {
        Options o;
        o.maxSetSize = maxSetSize;
        PointsTo pt(getOperation(), o);
        pt.print(llvm::outs());
    }
};

}  // namespace

namespace mlir::wtc {
void registerWTCPointsToPass() { PassRegistration<PointsToPass>(); }
}  // namespace mlir::wtc
