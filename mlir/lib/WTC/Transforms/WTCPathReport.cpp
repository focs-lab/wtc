// --wtc-path-report=root=F: what memory the path from F on touches, and
// which other threads' code touches it too. A report, for a person who
// wants to move, defer or merge work on a latency path and asks who would
// see it; nothing is rewritten.
//
// The unit is a field of a class (or a global variable), not an object:
// two objects of one class are one to the report, so it may name a thread
// that only ever touches the other object, and never the reverse. The sets
// of PointsTo.h would tell them apart, and do not finish on a program of a
// hundred thousand lines.
//
// For every field the path names, outside constructors, destructors and
// objects local to a function:
//
//   private    no other thread's code names it;
//   main       only main's does: as the program starts, once it has
//              stopped, or in between, which the report cannot tell;
//   read-only  other threads' code reads it, and nothing but start-up
//              (constructors, main) writes it;
//   kept       its address is stored in an object (a lambda that captures
//              it by reference): whoever has the object may use it;
//   shared     another thread's code writes it, or reads what the path
//              writes; the functions are named, with the entry point of a
//              thread each is reached from.
//
// An entry point is a function no code here calls: main, what a std::thread
// runs, a callback a library calls (one whose address goes straight to a
// function with no body here is one even if it is called here too). The
// path's own thread is the entry point F is reached from; with several, each
// is another thread to the others. An entry point is taken for one thread:
// what a loop starts many times, or a library calls from a pool, is not.
//
// A class the program copies (OrderInfo, a tick) is a value: its fields
// are touched wherever a copy is, which says nothing. Such classes are
// listed once; the field that holds them stands for them.
//
// A call through a pointer, a std::function's among them, may reach every
// function of its type whose address the program takes; a virtual one, every
// override. A pointer to a member function is not followed: what it calls is
// an entry point of its own. Nor is an access through a pointer of another
// type, or code the module does not have. Locks and the order in which
// threads start and stop are not read.

#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/PathFields.h"
#include "WTC/Transforms/Utils.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Demangle/Demangle.h"

#include <map>
#include <string>

using namespace mlir;
using namespace mlir::wtc;

namespace {

using Access = PathFields::Access;
constexpr unsigned kNone = PathFields::kNone, kRead = PathFields::kRead, kWrite = PathFields::kWrite;

class PathReportPass : public PassWrapper<PathReportPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(PathReportPass)
    PathReportPass() = default;
    PathReportPass(const PathReportPass &other) : PassWrapper(other) {}
    StringRef getArgument() const final { return "wtc-path-report"; }
    StringRef getDescription() const final {
        return "Say what memory a path touches and which other threads' code touches it too";
    }
    Option<std::string> root{*this, "root", llvm::cl::init(""),
                             llvm::cl::desc("The function the path begins at, by its qualified name or its symbol")};
    Option<unsigned> show{*this, "show", llvm::cl::init(4),
                          llvm::cl::desc("How many functions of other threads to name for each field (default 4)")};

    void runOnOperation() override;
};

void PathReportPass::runOnOperation() {
    ModuleOp module = getOperation();
    const SymbolNames names(module);
    markAllAnalysesPreserved();
    cir::FuncOp start = throughAliases(module, symbolIn<cir::FuncOp>(module, StringRef(root)));
    unsigned found = start ? 1 : 0;
    if (!start)
        for (cir::FuncOp f : module.getOps<cir::FuncOp>())
            if (!f.getBody().empty() && plainName(f) == root.getValue()) start = f, ++found;
    if (found != 1) {
        module.emitError() << "wtc: path: " << (found ? "several functions are" : "no function here is") << " named "
                           << root.getValue() << (found ? "; give the symbol" : "");
        return signalPassFailure();
    }
    PathFields pf(module);
    const llvm::DenseSet<Operation *> path = pf.from(start);
    // For every function, the entry points of other threads it is reached
    // from; the path's own are those that reach the root.
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 2>> others;
    llvm::SmallVector<Operation *> mine;
    auto reaches = [&](Operation *e) {
        for (Operation *f : pf.from(e)) others[f].push_back(e);
    };
    for (Operation *e : pf.entries()) {
        if (pf.from(e).contains(start)) mine.push_back(e);
        else reaches(e);
    }
    // Two entry points that reach the path are two threads that may be on
    // it at once: each is another thread to the other.
    if (mine.size() > 1) llvm::for_each(mine, reaches);

    enum { Private, ReadOnly, Main, Shared, Kept };
    unsigned count[5] = {};
    llvm::StringSet<> valuesOnPath;
    for (Operation *f : path)
        f->walk([&](cir::GetMemberOp gm) {
            auto r = dyn_cast<cir::RecordType>(cast<cir::PointerType>(gm.getAddr().getType()).getPointee());
            if (r && r.getName() && !isReservedName(r.getName().getValue()) && pf.copied.contains(r.getName().getValue()))
                valuesOnPath.insert(r.getName().getValue());
        });
    for (auto &[key, users] : pf.fields) {
        Access here;
        for (auto &[f, a] : users)
            if (path.contains(f)) {
                here.touch |= a.touch;
                if (!here.first) here.first = a.first;
                if (!here.firstWrite) here.firstWrite = a.firstWrite;
            }
        if (!(here.touch & (kRead | kWrite))) continue;
        const std::string what = PathFields::keyName(key);
        const bool writes = here.touch & kWrite;
        // The others that matter: whoever writes it, and where the path
        // writes, whoever reads it.
        llvm::SmallVector<std::pair<cir::FuncOp, Access *>> seen;
        bool any = false, otherWrites = false, beyondMain = false;
        Operation *kept = nullptr;
        for (auto &[f, a] : users) {
            if (a.kept && !kept) kept = a.kept;
            if (!(a.touch & (kRead | kWrite))) continue;
            auto it = others.find(f);
            if (it == others.end()) continue;
            any = true;
            const bool inMain = llvm::all_of(it->second, [](Operation *e) {
                const StringRef n = cast<cir::FuncOp>(e).getSymName();
                return n == "main" || n.starts_with("_GLOBAL__");  // global initialisers
            });
            const bool wrote = a.touch & kWrite;
            if (!writes && (!wrote || inMain)) continue;
            seen.push_back({cast<cir::FuncOp>(f), &a});
            if (!inMain) beyondMain = true, otherWrites |= wrote;
        }
        unsigned v = !any ? Private : seen.empty() ? ReadOnly : beyondMain ? Shared : Main;
        // An address kept may be used by code that does not name the field.
        if (v != Shared && kept) v = Kept;
        ++count[v];
        Operation *at = here.firstWrite ? here.firstWrite : here.first;
        auto d = at->emitRemark() << "wtc: path: " << what << (writes ? " written" : " read") << " here: ";
        if (v == Private) d << "no other thread's code names it";
        if (v == ReadOnly) d << "other threads' code only reads it";
        if (v == Main) d << "of the others only main's thread names it";
        if (v == Kept) {
            d << "its address is kept, and may be used where it is not named";
            d.attachNote(kept->getLoc()) << "kept here";
        }
        if (v == Private || v == ReadOnly || v == Kept) continue;
        if (v == Shared)
            d << "other threads' code " << (otherWrites ? "writes" : "reads") << " it";
        llvm::stable_sort(seen, [](auto &a, auto &b) {
            return (a.second->touch & kWrite) > (b.second->touch & kWrite);
        });
        for (unsigned i = 0; i < seen.size() && i < show; ++i) {
            auto &[f, a] = seen[i];
            const std::string e = pf.entryName(others[f].front());
            auto &n = d.attachNote(a->firstWrite ? a->firstWrite->getLoc() : a->first->getLoc());
            n << ((a->touch & kWrite) ? "written" : "read") << " by " << plainName(f);
            if (e != plainName(f)) n << ", reached from " << e;
            if (others[f].size() > 1) n << " and " << others[f].size() - 1 << " more";
        }
        if (seen.size() > show) d.attachNote(at->getLoc()) << "and by " << seen.size() - show << " more functions";
    }
    auto d = start.emitRemark() << "wtc: path: from " << plainName(start) << ", " << path.size()
                                << " functions: " << count[Private] << " fields no other thread's code names, "
                                << count[ReadOnly] << " it only reads, " << count[Main] << " only main's thread names, "
                                << count[Shared] << " shared, " << count[Kept] << " whose address is kept";
    if (mine.empty()) d.attachNote(start.getLoc()) << "nothing here calls it";
    for (Operation *e : mine) d.attachNote(e->getLoc()) << "runs on the thread of " << pf.entryName(e);
    // A class of values: whether one object of it is shared, its fields do
    // not say. Where both sides reach one by reference, it may be.
    llvm::SmallVector<StringRef> apart, maybe;
    for (StringRef cls : valuesOnPath.keys()) {
        unsigned here = kNone, there = kNone;
        for (auto &[f, t] : pf.byReference[cls]) {
            if (path.contains(f)) here |= t;
            if (others.count(f)) there |= t;
        }
        const bool may = (here && there && ((here | there) & kWrite));
        (may ? maybe : apart).push_back(cls);
    }
    auto list = [&](llvm::SmallVectorImpl<StringRef> &l, const char *what) {
        if (l.empty()) return;
        llvm::sort(l);
        auto &n = d.attachNote(start.getLoc()) << what;
        llvm::interleaveComma(l, n);
    };
    list(apart, "copied as values, not followed by field: ");
    list(maybe, "copied as values, not followed by field, and other threads' code reaches some by reference; look for "
                "one object both share: ");
}

}  // namespace

namespace mlir::wtc {
void registerWTCPathReportPass() { PassRegistration<PathReportPass>(); }
}  // namespace mlir::wtc
