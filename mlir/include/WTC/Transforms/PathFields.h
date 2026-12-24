#pragma once

// Which code touches which field, and on whose thread: what the path report
// (WTCPathReport.cpp) and the fusion report (FusionReport.h) both read.
//
// The unit is a field of a class, or a global, not an object; an entry point
// is a function no code here calls: main, what a std::thread runs, a
// callback a library calls. What is not followed is listed at the head of
// WTCPathReport.cpp.

#include "WTC/Transforms/VirtualCalls.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"

#include <map>
#include <memory>
#include <string>

namespace mlir::wtc {

// A function's name as the program writes it, and without its last
// parameter list, for a remark: "f(int)::$_0::operator()" for a lambda's.
std::string demangledName(cir::FuncOp f);
std::string plainName(cir::FuncOp f);
// A name of the standard library's, or one reserved for the implementation.
bool isReservedName(llvm::StringRef name);
// A function of theirs, by its symbol: a template's name begins with what it
// returns.
bool isSystemFunction(cir::FuncOp f);

class PathFields {
public:
    // Kept: its address is stored somewhere other than a local reference, a
    // lambda's capture say, and may be used where the field is not named.
    enum Touch : unsigned { kNone = 0, kRead = 1, kWrite = 2, kKept = 4 };
    struct Access {
        unsigned touch = kNone;
        Operation *first = nullptr;
        Operation *firstWrite = nullptr;
        Operation *kept = nullptr;
    };
    using Key = std::pair<std::string, std::string>;  // class (empty: a global), field

    explicit PathFields(ModuleOp module);

    // Every function f may call, itself included.
    llvm::DenseSet<Operation *> from(Operation *f) const;
    // The functions with a body here that a call may reach.
    llvm::SmallVector<cir::FuncOp, 4> targets(cir::CallOp call);
    // The entry points of threads, in module order.
    llvm::ArrayRef<Operation *> entries();
    std::string entryName(Operation *e) const;
    static std::string keyName(const Key &k) { return k.first.empty() ? "the global " + k.second : k.first + "::" + k.second; }

    llvm::SmallVector<cir::FuncOp> live;
    std::map<Key, llvm::MapVector<Operation *, Access>> fields;
    llvm::StringSet<> copied;  // the classes the program copies
    // Of those, what each function does to one it did not make itself.
    llvm::StringMap<llvm::DenseMap<Operation *, unsigned>> byReference;

private:
    void graph();
    llvm::SmallVector<Operation *> startedBy(Operation *e);
    void accesses(cir::FuncOp f);
    void follow(Value addr, Access &a, unsigned depth = 0);
    void values();

    ModuleOp module;
    std::unique_ptr<VirtualCallees> virtuals;
    llvm::DenseMap<Type, llvm::SmallVector<cir::FuncOp, 4>> byType;
    llvm::DenseMap<Operation *, llvm::SetVector<Operation *>> callees;
    llvm::DenseSet<Operation *> called, taken, handedOut;
    llvm::SetVector<Operation *> entryPoints;
    llvm::SmallVector<Operation *> starting;   // functions that start a thread
    llvm::DenseSet<Operation *> reachesStart;  // and those that may call one
};

}  // namespace mlir::wtc
