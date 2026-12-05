#pragma once

// The functions a virtual call may reach, by the class hierarchy of the
// module (class hierarchy analysis).
//
// A virtual call through a pointer to class T reads its callee from one
// slot of the object's vtable; it may reach the function in that slot of
// the vtable of T or of any class derived from T, of the call's
// signature. The module's records do not say which members are bases, so
// a class is taken to derive from T when it holds T, as a base or as a
// member, at any depth: more classes than derive from it, never fewer. A
// vtable whose class cannot be found among the module's records is taken
// to be one of them.
//
// The answer is complete only for the classes the module defines. A
// vtable the module only declares (a class of the system's libraries, or
// a class whose key function another translation unit defines) of T or of
// a class holding T leaves the call unresolved for targets(): no targets.
// A class another translation unit derives from T the module cannot see
// at all; a pass that must know every target asks only when the module is
// the whole program (ClosedWorld.h). A pass that only follows what may be
// reached asks visibleTargets(), the targets the module's own vtables
// show, and takes them as some of them.
//
// Used by the delegation of critical sections (which asks only of a whole
// program), and by the requirements of progress (ProgressRequirements.h),
// which follow a signal handler or a thread with a requirement into what
// it may reach.

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace mlir::wtc {

class VirtualCallees {
public:
    explicit VirtualCallees(ModuleOp module);

    // Whether the call reads its callee from a slot of a vtable.
    static bool isVirtual(cir::CallOp call);
    // The class a virtual call is made on, for remarks ("an object" when
    // its record has no name); nothing for a call that is not virtual.
    static std::optional<std::string> receiver(cir::CallOp call);

    // The functions the call may reach, as above; empty when the call is
    // not virtual or cannot be resolved.
    llvm::SmallVector<cir::FuncOp, 4> targets(cir::CallOp call);
    // The functions in the call's slot of the vtables the module defines,
    // even when a vtable it only declares may also be the object's: some
    // of what the call may reach, never all of it known to be. For a pass
    // that follows what may be reached (a requirement going down), where
    // a target too few only reaches less, as an unresolved call does.
    llvm::SmallVector<cir::FuncOp, 4> visibleTargets(cir::CallOp call);

private:
    llvm::SmallVector<cir::FuncOp, 4> resolve(cir::CallOp call, bool visible);
    struct VTable {
        std::string cls;  // the class, demangled and squashed; empty when unknown
        ArrayAttr data;   // its groups; null for a vtable only declared here
    };
    bool mayDerive(const VTable &vt, const std::string &T);
    bool holds(const std::string &outer, const std::string &inner);
    bool holdsRec(cir::RecordType r, const std::string &inner);

    ModuleOp module;
    std::vector<VTable> vtables;
    llvm::StringMap<cir::RecordType> records;
    std::map<std::string, bool> holdsMemo;
    // Each call's answer: [0] complete, [1] visible.
    llvm::DenseMap<Operation *, llvm::SmallVector<cir::FuncOp, 4>> cache[2];
};

} // namespace mlir::wtc
