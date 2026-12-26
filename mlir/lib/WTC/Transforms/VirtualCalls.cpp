#include "WTC/Transforms/VirtualCalls.h"

#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/LiftNames.h"
#include "WTC/Transforms/Utils.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"

#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Demangle/Demangle.h"

namespace mlir::wtc {

VirtualCallees::VirtualCallees(ModuleOp module) : module(module) {
    module.walk([&](Operation *op) {
        auto note = [&](Type t) {
            t.walk([&](cir::RecordType r) {
                if (r.getName()) records.try_emplace(squashSpaces(r.getName().getValue()), r);
            });
        };
        for (Type t : op->getResultTypes()) note(t);
        if (auto g = dyn_cast<cir::GlobalOp>(op)) note(g.getSymType());
        if (auto f = dyn_cast<cir::FuncOp>(op)) note(f.getFunctionType());
    });
    module.walk([&](cir::GlobalOp g) {
        llvm::StringRef sym = g.getSymName();
        if (!sym.starts_with("_ZTV")) return;
        VTable vt;
        std::string d = llvm::demangle(sym.str());
        if (llvm::StringRef(d).starts_with("vtable for ")) vt.cls = squashSpaces(llvm::StringRef(d).drop_front(11));
        if (auto init = dyn_cast_or_null<cir::VTableAttr>(g.getInitialValue().value_or(Attribute())))
            vt.data = init.getData();
        else if (!g.isDeclaration())
            return;
        vtables.push_back(vt);
    });
}

bool VirtualCallees::isVirtual(cir::CallOp call) {
    if (!call.isIndirect() || call->getNumOperands() == 0) return false;
    auto load = traceToLocalRoot(call->getOperand(0)).getDefiningOp<cir::LoadOp>();
    return load && load.getAddr().getDefiningOp<cir::VTableGetVirtualFnAddrOp>();
}

std::optional<std::string> VirtualCallees::receiver(cir::CallOp call) {
    const unsigned object = firstRealOperand(call);
    if (!isVirtual(call) || call.getArgOperands().size() <= object) return std::nullopt;
    auto self = dyn_cast<cir::PointerType>(call.getArgOperands()[object].getType());
    llvm::StringRef n = self ? recordName(self.getPointee()) : llvm::StringRef();
    return n.empty() ? std::string("an object") : n.str();
}

llvm::SmallVector<cir::FuncOp, 4> VirtualCallees::targets(cir::CallOp call) { return resolve(call, false); }

llvm::SmallVector<cir::FuncOp, 4> VirtualCallees::visibleTargets(cir::CallOp call) { return resolve(call, true); }

llvm::SmallVector<cir::FuncOp, 4> VirtualCallees::resolve(cir::CallOp call, bool visible) {
    auto &answers = cache[visible];
    Operation *key = call.getOperation();
    if (auto it = answers.find(key); it != answers.end()) return it->second;
    llvm::SmallVector<cir::FuncOp, 4> out;
    if (!isVirtual(call)) return answers[key] = out;
    auto load = traceToLocalRoot(call->getOperand(0)).getDefiningOp<cir::LoadOp>();
    auto slot = load.getAddr().getDefiningOp<cir::VTableGetVirtualFnAddrOp>();
    auto args = call.getArgOperands();
    // A result returned through memory is ahead of the object.
    const unsigned object = firstRealOperand(call);
    if (args.size() <= object) return answers[key] = out;
    auto self = dyn_cast<cir::PointerType>(args[object].getType());
    auto cls = self ? dyn_cast<cir::RecordType>(self.getPointee()) : cir::RecordType();
    if (!cls || !cls.getName()) return answers[key] = out;
    const std::string T = classKey(cls);
    // The classes of the system's libraries that are abstract: an object
    // of theirs is always of a derived class, whose vtable a program that
    // makes it has. std::thread::_State declares _M_run pure;
    // std::thread's constructor makes a _State_impl.
    static const llvm::StringSet<> abstractLibrary = {"std::thread::_State"};
    // The slot's index in a vtable's array: past the offset to the top
    // and the type_info. A class with virtual bases has their offsets ahead
    // of those, and where its functions begin is not said: any of them may
    // be the one.
    const uint64_t first = 2, index = first + slot.getIndex();
    auto function = [&](Attribute entry) {
        auto view = dyn_cast<cir::GlobalViewAttr>(entry);
        return view ? symbolIn<cir::FuncOp>(module, view.getSymbol().getValue()) : cir::FuncOp();
    };
    llvm::SetVector<Operation *> seen;
    for (const VTable &vt : vtables) {
        if (!vt.data) {
            // A class of the system's libraries derives from no class of
            // the program's: only one whose record the module has can
            // hold T.
            if (vt.cls.empty() || !records.count(vt.cls) || (vt.cls != T && !holds(vt.cls, T))) continue;
            if (abstractLibrary.contains(vt.cls)) continue;
            // The object may be of that class, whose function in the slot
            // is not known here: all targets are not known, though the
            // module's own classes' are.
            if (visible) continue;
            return answers[key] = llvm::SmallVector<cir::FuncOp, 4>();
        }
        if (!mayDerive(vt, T)) continue;
        for (Attribute group : vt.data) {
            auto arr = dyn_cast<cir::ConstArrayAttr>(group);
            if (!arr) continue;
            auto elts = dyn_cast<ArrayAttr>(arr.getElts());
            if (!elts || elts.size() <= index) continue;
            llvm::ArrayRef<Attribute> entries = elts.getValue();
            if (function(entries[first])) entries = entries.slice(index, 1);
            for (Attribute entry : entries) {
                // A destructor's slot may name an alias (D1 of D2).
                auto f = throughAliases(module, function(entry));
                if (!f) continue;
                // The call's signature, the object aside.
                auto ft = f.getFunctionType();
                if (ft.getNumInputs() != args.size()) continue;
                bool same = true;
                for (unsigned i = 0; i < args.size(); ++i) same &= i == object || ft.getInput(i) == args[i].getType();
                if (same && seen.insert(f.getOperation())) out.push_back(f);
            }
        }
    }
    return answers[key] = out;
}

// Whether a vtable's class may be T or derive from T: its record, found by
// the vtable's name or as the object of a function in it, is T or holds T.
// A class that overrides nothing has in the slot what T's own vtable has
// there, so the functions' objects stand for it; a vtable nothing can be
// said of is taken to be one.
bool VirtualCallees::mayDerive(const VTable &vt, const std::string &T) {
    bool known = false;
    if (!vt.cls.empty() && records.count(vt.cls)) {
        known = true;
        if (vt.cls == T || holds(vt.cls, T)) return true;
    }
    for (Attribute group : vt.data) {
        auto arr = dyn_cast<cir::ConstArrayAttr>(group);
        auto elts = arr ? dyn_cast<ArrayAttr>(arr.getElts()) : ArrayAttr();
        if (!elts) continue;
        for (Attribute e : elts) {
            auto view = dyn_cast<cir::GlobalViewAttr>(e);
            auto f = view ? symbolIn<cir::FuncOp>(module, view.getSymbol().getValue()) : cir::FuncOp();
            if (!f || f.getFunctionType().getNumInputs() == 0) continue;
            const unsigned object = f.getNumArguments() >= 2 && f.getArgAttr(0, "llvm.sret") ? 1 : 0;
            auto ptr = dyn_cast<cir::PointerType>(f.getFunctionType().getInput(object));
            auto r = ptr ? dyn_cast<cir::RecordType>(ptr.getPointee()) : cir::RecordType();
            if (!r || !r.getName()) continue;
            known = true;
            if (classKey(r) == T || holdsRec(r, T)) return true;
        }
    }
    return !known;
}

// Whether the record named `outer` (squashed) holds a record of the class
// `inner` (classKey), at any depth; true when `outer` is not among the
// module's records, which cannot be read.
bool VirtualCallees::holds(const std::string &outer, const std::string &inner) {
    auto rec = records.find(outer);
    if (rec == records.end()) return true;
    return holdsRec(rec->second, inner);
}

bool VirtualCallees::holdsRec(cir::RecordType r, const std::string &inner) {
    std::string key = squashSpaces(r.getName() ? r.getName().getValue() : "") + "\n" + inner;
    auto it = holdsMemo.find(key);
    if (it != holdsMemo.end()) return it->second;
    holdsMemo[key] = false;  // a record that holds itself through a cycle
    bool found = false;
    for (Type m : r.getMembers()) {
        while (auto arr = dyn_cast<cir::ArrayType>(m)) m = arr.getElementType();
        auto mr = dyn_cast<cir::RecordType>(m);
        if (!mr) continue;
        if ((mr.getName() && classKey(mr) == inner) || holdsRec(mr, inner)) {
            found = true;
            break;
        }
    }
    return holdsMemo[key] = found;
}

} // namespace mlir::wtc
