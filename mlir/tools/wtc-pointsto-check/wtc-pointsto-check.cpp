// Checks of the points-to solver (PointsToSolver.h) that need no module:
//
//   wtc-pointsto-check merge-gone-midway       a node merged away while its
//   wtc-pointsto-check merge-gone-midway-both  delta is passed on (OK/LOST)
//   wtc-pointsto-check copy-budget             a copy of many pairs stops
//                                              near the work budget
//   wtc-pointsto-check copy-everything-budget  so does one pair too long to
//                                              follow byte by byte
//   wtc-pointsto-check fuzz FIRST LAST         random constraint systems,
//                                              one per seed, each solved in
//                                              two rounds and its solution
//                                              checked against every
//                                              constraint
//
// The fuzzer's check is the solver's contract: every constraint holds of
// the final sets (a location's collapsed object stands for all of its
// locations; a copy past an object's end, undefined, need not be followed).
// Some objects are tables (vtable groups), which only the reads marked as
// the C++ ABI's read: the check demands a table's contents only of those,
// and, when none of them may point into a table, that a location only a
// table holds reaches no other node. A violation is a fact the solution
// lacks, or a table read otherwise; WTC_FUZZ_DUMP=1 prints the first few
// violated copies.
#include "WTC/Transforms/PointsToSolver.h"

#include "llvm/ADT/DenseSet.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace mlir::wtc::pointsto;

namespace {

// n = contents(o+8) and v form a copy cycle; v carries a field step that
// leaves o, so applying it to a location of o collapses o, which merges
// contents(o+0) with the cycle's representative while that representative
// is being processed. t is a successor of the cycle and must end up
// holding o's location. With `keepHas`, contents(o+0) has already passed
// o's location on before the merge.
int mergeGoneMidway(bool keepHas) {
    Solver s;
    const Object o = s.addObject({0, 8}, 16, "o");
    const Object q = s.addObject({0}, 8, "q");
    const Loc o0 = s.location(o, 0), o8 = s.location(o, 8), q0 = s.firstLocation(q);
    const Node n = s.contents(o8);
    const Node v = s.addNode(), t = s.addNode(), d = s.addNode();
    s.field(v, d, 100);
    s.copy(n, v);
    s.copy(v, n);
    s.copy(n, t);
    s.addressOf(n, q0);
    if (keepHas) s.addressOf(s.contents(o0), o0);
    s.solve();
    s.addressOf(v, o0);
    s.solve();
    const bool ok = s.pointsTo(t).test(s.firstLocation(o));
    std::printf("%s\n", ok ? "OK" : "LOST: the successor misses o's location");
    return ok ? 0 : 1;
}

// What kind each violated constraint was, over a run.
unsigned violatedKinds[12];

// One random system; the number of constraints its solution violates.
unsigned fuzz(unsigned seed) {
    std::mt19937 rng(seed);
    auto R = [&](unsigned n) { return unsigned(rng() % n); };
    Options opt;
    opt.maxSetSize = 0;
    opt.typeFilters = false;
    Solver s(opt);
    std::vector<Loc> locs;
    const unsigned nObj = 3 + R(5);
    for (unsigned i = 0; i < nObj; ++i) {
        const unsigned nf = 1 + R(4);
        std::vector<uint64_t> offs;
        for (unsigned f = 0; f < nf; ++f) offs.push_back(8 * f);
        const Object o = s.addObject(offs, 8 * nf, "o" + std::to_string(i));
        // Some objects are tables (vtable groups) only the ABI's reads read.
        if (R(4) == 0) s.table(o);
        for (unsigned f = 0; f < nf; ++f) locs.push_back(s.location(o, 8 * f));
    }
    // A location only a table holds: what reads it can only have read the
    // table, with one of the ABI's reads.
    Loc secret = kNone, inTable = kNone;
    for (Loc l : locs)
        if (s.isTable(s.objectOf(l)) && inTable == kNone && R(2)) inTable = l;
    if (inTable != kNone) {
        secret = s.firstLocation(s.addObject({0}, 8, "secret"));
        s.addressOf(s.contents(inTable), secret);
    }
    std::vector<Node> nodes;
    for (unsigned i = 0, k = 6 + R(10); i < k; ++i) nodes.push_back(s.addNode());
    // A table's contents are read only through its locations, by the reads
    // the rule is about, never as a node of their own.
    for (Loc l : locs)
        if (!s.isTable(s.objectOf(l))) nodes.push_back(s.contents(l));
    auto N = [&]() { return nodes[R(nodes.size())]; };
    auto L = [&]() { return locs[R(locs.size())]; };
    enum Kind { Copy, Load, Store, Field, FieldAnywhere, ByteStrideCollapse, ByteWalk, CopyBytes, LoadRange, StoreRange, TableRead, ByteStep };
    struct C {
        Kind kind;
        Node a, b;
        int64_t off;
        bool abi = false;  // a read of the C++ ABI's, which reads tables
        bool reinterpreting = false, toEmpty = false;  // a byte step's
    };
    std::vector<C> rec;
    auto addSome = [&](unsigned k) {
        for (unsigned i = 0; i < k; ++i) {
            switch (R(13)) {
            case 0:
            case 1: s.addressOf(N(), L()); break;
            case 2:
            case 3: {
                const Node a = N(), b = N();
                s.copy(a, b);
                rec.push_back({Copy, a, b, 0});
                break;
            }
            case 4: {
                const Node a = N(), b = N();
                const bool abi = R(3) == 0;
                s.load(a, b, abi);
                rec.push_back({Load, a, b, 0, abi});
                break;
            }
            case 5: {
                const Node a = N(), b = N();
                s.store(a, b);
                rec.push_back({Store, a, b, 0});
                break;
            }
            case 6: {
                const Node a = N(), b = N();
                const int64_t off = int64_t(8 * R(6)) - 8;
                s.field(a, b, off);
                rec.push_back({Field, a, b, off});
                break;
            }
            case 7:
                if (R(4) == 0) {
                    const Node a = N(), b = N();
                    s.fieldAnywhere(a, b);
                    rec.push_back({FieldAnywhere, a, b, 0});
                } else {
                    s.copy(N(), N());
                }
                break;
            case 8: {
                const Node a = N(), b = N();
                const bool bytes = R(2), reinterpreting = R(2);
                if (!bytes) s.copy(a, b);  // as the client does for a typed stride
                s.stride(a, b, bytes, reinterpreting);
                if (bytes) rec.push_back({reinterpreting ? ByteStrideCollapse : ByteWalk, a, b, 0});
                break;
            }
            case 9: {
                const Node a = N(), b = N();
                const uint64_t len = R(3) ? 8 * (1 + R(3)) : 0;
                s.copyBytes(a, b, len);
                rec.push_back({CopyBytes, a, b, int64_t(len)});
                break;
            }
            case 10: {
                const Node a = N(), b = N();
                const uint64_t len = 8 * (1 + R(2));
                const bool abi = R(3) == 0;
                s.loadRange(a, b, len, abi);
                rec.push_back({LoadRange, a, b, int64_t(len), abi});
                break;
            }
            case 11: {
                const Node a = N(), b = N();
                const uint64_t len = 8 * (1 + R(2));
                s.storeRange(a, b, len);
                rec.push_back({StoreRange, a, b, int64_t(len)});
                break;
            }
            case 12: {
                // A byte pointer moved by a constant, by any number of bytes,
                // either way, sometimes out of the object.
                const Node a = N(), b = N();
                const int64_t off = int64_t(R(49)) - 16;
                const bool reinterpreting = R(2), toEmpty = R(3) == 0;
                s.byteStep(a, b, off, reinterpreting, toEmpty);
                C r{ByteStep, a, b, off};
                r.reinterpreting = reinterpreting;
                r.toEmpty = toEmpty;
                rec.push_back(r);
                break;
            }
            }
        }
    };
    addSome(10 + R(30));
    s.solve();
    addSome(5 + R(20));
    s.solve();
    if (s.stopped()) return 0;
    auto canonical = [&](Loc l) {
        if (l == s.anything) return l;
        const Object o = s.objectOf(l);
        return s.isCollapsed(o) ? s.firstLocation(o) : l;
    };
    auto covers = [&](Node n, Loc l) {
        const LocSet &p = s.pointsTo(n);
        if (p.test(s.anything)) return true;
        for (Loc x : p)
            if (canonical(x) == canonical(l)) return true;
        return false;
    };
    auto locAt = [&](Object o, int64_t off) {
        if (s.isCollapsed(o)) return s.firstLocation(o);
        const Loc t = s.location(o, off);
        return t == kNone ? s.firstLocation(o) : t;
    };
    auto sizeOfObj = [&](Object o) { return s.fieldsOf(o).back().first + 8; };
    unsigned violations = 0;
    for (const C &c : rec) {
        const unsigned before = violations;
        const LocSet pa = s.pointsTo(c.a);
        if (pa.test(s.anything)) continue;
        for (Loc l : pa) {
            const Object o = s.objectOf(l);
            switch (c.kind) {
            case Copy:
                violations += !covers(c.b, l);
                break;
            case Load:
                if (s.isTable(o) && !c.abi) break;  // only the ABI's reads read a table
                for (Loc x : s.holds(l)) violations += !covers(c.b, x);
                break;
            case Store:
                for (Loc x : s.pointsTo(c.b)) violations += !covers(s.contents(l), x) && !s.holds(l).test(x);
                break;
            case FieldAnywhere:
            case ByteStrideCollapse:
                violations += !covers(c.b, s.firstLocation(o));
                break;
            case ByteWalk:
                for (auto &f : s.fieldsOf(o)) violations += !covers(c.b, f.second);
                break;
            case LoadRange:
            case StoreRange:
                if (c.kind == LoadRange && s.isTable(o) && !c.abi) break;
                for (int64_t k = 0; k < c.off; ++k) {
                    const int64_t off = int64_t(s.offsetOf(l)) + k;
                    if (!s.isCollapsed(o) && s.location(o, off) == kNone) break;
                    const Loc t = locAt(o, off);
                    if (c.kind == LoadRange) {
                        for (Loc x : s.holds(t)) violations += !covers(c.b, x);
                    } else {
                        for (Loc x : s.pointsTo(c.b)) violations += !covers(s.contents(t), x) && !s.holds(t).test(x);
                    }
                }
                break;
            case CopyBytes: {
                const LocSet pb = s.pointsTo(c.b);
                if (pb.test(s.anything)) break;
                for (Loc src : pb) {
                    const Object os = s.objectOf(src);
                    if (s.isTable(os)) continue;  // a copy of bytes reads no table
                    const int64_t n = c.off ? c.off : int64_t(sizeOfObj(os)) - int64_t(s.offsetOf(src));
                    for (int64_t k = 0; k < n; ++k) {
                        const int64_t so = int64_t(s.offsetOf(src)) + k, d = int64_t(s.offsetOf(l)) + k;
                        // Past either object's end the copy is undefined: the
                        // solver may stop there (or collapse the object).
                        if (so >= int64_t(sizeOfObj(os)) || d >= int64_t(sizeOfObj(o))) break;
                        const Loc from = locAt(os, so), to = locAt(o, d);
                        for (Loc x : s.holds(from))
                            if (!covers(s.contents(to), x) && !s.holds(to).test(x)) {
                                ++violations;
                                if (getenv("WTC_FUZZ_DUMP") && violations < 4)
                                    std::printf("copy dst-loc %u (obj %u+%lld, coll %d) src-loc %u (obj %u+%lld, coll %d) k %lld len %lld: "
                                                "from %u to %u lacks %u; a %u b %u\n",
                                                l, o, (long long)s.offsetOf(l), (int)s.isCollapsed(o), src, os,
                                                (long long)s.offsetOf(src), (int)s.isCollapsed(os), (long long)k,
                                                (long long)c.off, from, to, x, c.a, c.b);
                            }
                    }
                }
                break;
            }
            case ByteStep: {
                // The pointer may be at any byte of its location or just past
                // it (one past an array's end, or the object's); each
                // position moved by the constant and inside the object
                // (just past the end standing for the last location) is
                // held. A collapsed object's first location stands for all
                // of it.
                if (s.isCollapsed(o) && l == s.firstLocation(o)) {
                    violations += !covers(c.b, l);
                    break;
                }
                const int64_t size = int64_t(sizeOfObj(o)), lo = int64_t(s.offsetOf(l));
                const int64_t hi = lo + 9;
                for (int64_t p = lo; p < hi; ++p) {
                    const int64_t t = p + c.off;
                    if (t < 0 || t > size) continue;
                    const Loc want = locAt(o, t == size ? size - 1 : t);
                    if (!covers(c.b, want)) {
                        ++violations;
                        if (getenv("WTC_FUZZ_DUMP") && violations < 4)
                            std::printf("step loc %u (obj %u+%lld, coll %d) off %lld, at %lld -> %lld = loc %u missing\n", l, o,
                                        (long long)lo, (int)s.isCollapsed(o), (long long)c.off, (long long)p, (long long)t, want);
                    }
                }
                break;
            }
            case Field: {
                Loc t = s.isCollapsed(o) ? s.firstLocation(o) : s.location(o, int64_t(s.offsetOf(l)) + c.off);
                if (t == kNone) t = s.firstLocation(o);
                violations += !covers(c.b, t);
                break;
            }
            }
        }
        violatedKinds[c.kind] += violations - before;
    }
    // The rule's own invariant: when no ABI read may point into a table, the
    // location only a table holds reaches no node but a table's contents.
    if (secret != kNone) {
        bool abiReadsTable = false;
        for (const C &c : rec)
            if (c.abi)
                for (Loc l : s.pointsTo(c.a)) abiReadsTable |= l == s.anything || s.isTable(s.objectOf(l));
        if (!abiReadsTable) {
            llvm::DenseSet<Node> tableContents;
            for (Loc l : locs)
                if (s.isTable(s.objectOf(l))) tableContents.insert(s.representative(s.contents(l)));
            unsigned leaks = 0;
            for (Node n : nodes)
                if (!tableContents.contains(s.representative(n)) && s.pointsTo(n).test(secret)) ++leaks;
            violations += leaks;
            violatedKinds[TableRead] += leaks;
            if (leaks && getenv("WTC_FUZZ_DUMP")) std::printf("a table's location reached %u nodes\n", leaks);
        }
    }
    return violations;
}

// Whether a solve under a budget stopped, counted it spent, and did at
// most one propagation of a set past it: every other step is one, and
// the budget is asked before each.
int reportBudget(Solver &s, const Options &opt, unsigned locations) {
    const Stats st = s.stats();
    const unsigned long steps = st.applied + st.propagated + st.scanned;
    const bool ok = steps <= opt.workBudget + locations && s.budgetSpent();
    std::printf("steps %lu, budget %lu, stopped %d: %s\n", steps, opt.workBudget, (int)s.budgetSpent(),
                ok ? "OK" : "OVER");
    return ok ? 0 : 1;
}

// One copy between two pointers that each point to many objects, under a
// small work budget: the solver stops past it by at most one propagation
// of a set, however many pairs remain.
int copyBudget() {
    Options opt;
    opt.workBudget = 1000;
    Solver s(opt);
    const Node dst = s.addNode(), src = s.addNode();
    unsigned locations = 0;
    for (unsigned i = 0; i < 300; ++i) {
        std::vector<uint64_t> offs;
        for (unsigned f = 0; f < 64; ++f) offs.push_back(8 * f);
        const Object a = s.addObject(offs, 512, "d" + std::to_string(i));
        const Object b = s.addObject(offs, 512, "s" + std::to_string(i));
        s.addressOf(dst, s.firstLocation(a));
        s.addressOf(src, s.firstLocation(b));
        locations += 128;
    }
    s.copyBytes(dst, src, 0);
    s.solve();
    return reportBudget(s, opt, locations);
}

// One copied pair too long to follow byte by byte (16 KiB, more than 4096
// bytes), which takes every location of the source to every one of the
// destination: 2048 x 2048 pairs under a budget of 1000. The budget is
// asked inside that loop too, and the solve counts it spent.
int copyEverythingBudget() {
    Options opt;
    opt.workBudget = 1000;
    Solver s(opt);
    const Node dst = s.addNode(), src = s.addNode();
    std::vector<uint64_t> offs;
    for (unsigned f = 0; f < 2048; ++f) offs.push_back(8 * f);
    const Object a = s.addObject(offs, 8 * 2048, "d");
    const Object b = s.addObject(offs, 8 * 2048, "s");
    s.addressOf(dst, s.firstLocation(a));
    s.addressOf(src, s.firstLocation(b));
    s.copyBytes(dst, src, 0);  // to the end of the source
    s.solve();
    return reportBudget(s, opt, 2 * 2048);
}

} // namespace

int main(int argc, char **argv) {
    if (argc >= 2 && !std::strcmp(argv[1], "merge-gone-midway")) return mergeGoneMidway(false);
    if (argc >= 2 && !std::strcmp(argv[1], "merge-gone-midway-both")) return mergeGoneMidway(true);
    if (argc >= 2 && !std::strcmp(argv[1], "copy-budget")) return copyBudget();
    if (argc >= 2 && !std::strcmp(argv[1], "copy-everything-budget")) return copyEverythingBudget();
    if (argc >= 4 && !std::strcmp(argv[1], "fuzz")) {
        const unsigned first = std::atoi(argv[2]), last = std::atoi(argv[3]);
        unsigned bad = 0, total = 0;
        for (unsigned seed = first; seed <= last; ++seed) {
            if (unsigned v = fuzz(seed)) {
                ++bad;
                if (bad <= 5) std::printf("seed %u: %u constraints violated\n", seed, v);
            }
            total++;
        }
        std::printf("seeds %u, with a violated constraint %u\n", total, bad);
        if (bad) {
            std::printf("violated, by kind (copy, load, store, field, field anywhere, collapsing stride, walk, copy of bytes, "
                        "load of a range, store of a range, a table read by other than the ABI, a byte step):");
            for (unsigned k : violatedKinds) std::printf(" %u", k);
            std::printf("\n");
        }
        return bad ? 1 : 0;
    }
    std::fprintf(stderr, "usage: wtc-pointsto-check merge-gone-midway | merge-gone-midway-both | copy-budget | "
                         "copy-everything-budget | "
                         "fuzz FIRST LAST\n");
    return 2;
}
