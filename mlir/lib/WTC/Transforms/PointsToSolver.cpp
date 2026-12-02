#include "WTC/Transforms/PointsToSolver.h"

#include <algorithm>

using namespace mlir::wtc::pointsto;

Solver::Solver(Options o) : options(o) {
    // "anything": one location, standing for every location. What is
    // stored through it is its contents, which every load reads once
    // something has been.
    const Object any = addOpaqueObject("anything", true);
    anything = firstLocation(any);
}

Object Solver::addObject(llvm::ArrayRef<uint64_t> fieldOffsets, uint64_t size, std::string name, Layout layout) {
    ObjectData o;
    o.name = std::move(name);
    o.size = size;
    o.layout = std::move(layout);
    std::vector<uint64_t> offs(fieldOffsets.begin(), fieldOffsets.end());
    offs.push_back(0);
    llvm::sort(offs);
    offs.erase(std::unique(offs.begin(), offs.end()), offs.end());
    const Object id = objects.size();
    for (uint64_t off : offs) {
        if (size && off >= size) continue;
        const Loc l = locations.size();
        locations.push_back({id, off, addNode()});
        o.fields.push_back({off, l});
    }
    objects.push_back(std::move(o));
    ++counts.objects;
    return id;
}

Object Solver::addOpaqueObject(std::string name, bool everyOffset) {
    const Object o = addObject({0}, 0, std::move(name));
    objects[o].collapsed = everyOffset;
    return o;
}

Loc Solver::location(Object o, int64_t offset) {
    ObjectData &ob = objects[o];
    if (ob.collapsed) return ob.fields.front().second;
    if (ob.layout.normalize) offset = ob.layout.normalize(offset);
    if (offset == kNoOffset || offset < 0 || (ob.size && uint64_t(offset) >= ob.size)) return kNone;
    // The field that holds the byte: the last one at or before it.
    auto it = std::upper_bound(ob.fields.begin(), ob.fields.end(), uint64_t(offset),
                               [](uint64_t v, const std::pair<uint64_t, Loc> &f) { return v < f.first; });
    if (it == ob.fields.begin()) return ob.fields.front().second;
    return std::prev(it)->second;
}

void Solver::collapse(Object o) {
    ObjectData &ob = objects[o];
    if (ob.collapsed) return;
    ob.collapsed = true;
    ob.why = reason;
    ob.whySite = applying;
    ++counts.collapsed;
    // One location: every field's contents become the first's.
    const Node keep = locations[ob.fields.front().second].contents;
    for (auto &[off, l] : ob.fields) merge(keep, locations[l].contents);
}

void Solver::stepOut(Object o) {
    // An object is a whole allocation (an alloca, a global, a heap site):
    // past its bounds there is no other object of the program's to reach.
    ++counts.outOfBounds;
    reason = "a step or a copy out of the object";
    collapse(o);
    reason = "the client";
}

Node Solver::addNode() {
    pts.emplace_back();
    done.emplace_back();
    succ.emplace_back();
    succSet.emplace_back();
    cons.emplace_back();
    queued.push_back(false);
    rep.push_back(rep.size());
    ++counts.nodes;
    return rep.size() - 1;
}

Node Solver::find(Node n) {
    while (rep[n] != n) n = rep[n] = rep[rep[n]];
    return n;
}

void Solver::push(Node n) {
    n = find(n);
    if (queued[n]) return;
    queued[n] = true;
    work.push_back(n);
}

void Solver::add(Node n, Loc l) {
    n = find(n);
    if (pts[n].test(anything)) return;  // it holds every location already
    if (l == anything) return widen(n);
    if (pts[n].test_and_set(l)) push(n);
}

void Solver::widen(Node n, bool byBound) {
    n = find(n);
    if (stopNode != kNone && find(stopNode) == n) {
        halted = true;
        if (!pts[n].test(anything) && !stopWiden.byBound && stopWiden.from == kNone) {
            stopWiden.held = pts[n];
            stopWiden.byBound = byBound;
            stopWiden.from = byBound ? kNone : widening;
        }
    }
    if (pts[n].test(anything) && pts[n].count() == 1) return;
    pts[n].clear();
    pts[n].set(anything);
    // Its constraints apply again, to "anything", which covers what they
    // applied to before.
    done[n].clear();
    if (byBound) {
        ++counts.widened;
        if (firstBound == kNone) firstBound = n;
    }
    push(n);
}

void Solver::edge(Node a, Node b) {
    a = find(a);
    b = find(b);
    if (a == b || !succSet[a].insert(b).second) return;
    succ[a].push_back(b);
    if (pts[a].test(anything)) return widen(b);
    if (pts[b].test(anything)) return;
    if (pts[b] |= pts[a]) push(b);
}

void Solver::addConstraint(Node n, Constraint c, bool applyNow) {
    n = find(n);
    const unsigned id = constraints.size();
    if (c.site == kNone) c.site = site;
    constraints.push_back(c);
    cons[n].push_back(id);
    ++counts.constraints;
    // What n has already passed on gets the new constraint now; the rest
    // when n is next taken from the work list.
    if (!applyNow) return;
    llvm::SmallVector<Loc, 16> old;
    for (Loc l : done[n]) old.push_back(l);
    for (Loc l : old) apply(constraints[id], l);
}

void Solver::addressOf(Node n, Loc l) { add(n, l); }
void Solver::copy(Node from, Node to) { edge(from, to); }

void Solver::load(Node ptr, Node dst, bool abi) {
    loads.push_back(dst);
    if (storedAnywhere) edge(contents(anything), dst);
    Constraint c{Kind::Load, ptr, dst};
    c.abi = abi;
    addConstraint(ptr, c);
}

void Solver::store(Node ptr, Node src) { addConstraint(ptr, {Kind::Store, ptr, src}); }

void Solver::field(Node ptr, Node dst, int64_t offset) {
    Constraint c{Kind::Field, ptr, dst};
    c.offset = offset;
    addConstraint(ptr, c);
}

void Solver::fieldAnywhere(Node ptr, Node dst) { addConstraint(ptr, {Kind::FieldAnywhere, ptr, dst}); }

void Solver::stride(Node ptr, Node dst, bool bytes, bool reinterpreting) {
    addConstraint(ptr, {!bytes ? Kind::Stride : reinterpreting ? Kind::ByteStride : Kind::ByteWalk, ptr, dst});
}

void Solver::byteStep(Node ptr, Node dst, int64_t offset, bool reinterpreting, bool toEmpty) {
    Constraint c{Kind::ByteStep, ptr, dst};
    c.offset = offset;
    c.reinterpreting = reinterpreting;
    c.toEmpty = toEmpty;
    addConstraint(ptr, c);
}

void Solver::loadRange(Node ptr, Node dst, uint64_t length, bool abi) {
    loads.push_back(dst);
    if (storedAnywhere) edge(contents(anything), dst);
    Constraint c{Kind::LoadRange, ptr, dst};
    c.length = length;
    c.abi = abi;
    addConstraint(ptr, c);
}

void Solver::storeRange(Node ptr, Node src, uint64_t length) {
    Constraint c{Kind::StoreRange, ptr, src};
    c.length = length;
    addConstraint(ptr, c);
}

void Solver::copyBytes(Node dstPtr, Node srcPtr, uint64_t length) {
    // One constraint at each end, so that a location either end passes on
    // pairs with what the other has passed on. What both have passed on
    // already pairs once, through the first.
    const unsigned pair = constraints.size();
    Constraint d{Kind::CopyDst, dstPtr, srcPtr};
    d.length = length;
    d.callback = pair;
    Constraint s{Kind::CopySrc, srcPtr, dstPtr};
    s.length = length;
    s.callback = pair;
    addConstraint(dstPtr, d);
    addConstraint(srcPtr, s, false);
}

void Solver::filter(Node ptr, Node dst, unsigned kind) {
    Constraint c{Kind::Filter, ptr, dst};
    c.callback = kind;
    addConstraint(ptr, c);
}

bool Solver::passes(unsigned kind, Loc l) {
    if (kind >= filterKnown.size()) {
        filterKnown.resize(kind + 1);
        filterPass.resize(kind + 1);
    }
    if (filterKnown[kind].test(l)) return filterPass[kind].test(l);
    filterKnown[kind].set(l);
    const bool yes = !filterPasses || filterPasses(kind, l);
    if (yes) filterPass[kind].set(l);
    return yes;
}

void Solver::allow(unsigned kind, Loc l) {
    passes(kind, l);
    if (filterPass[kind].test(l)) return;
    filterPass[kind].set(l);
    auto it = held.find({kind, l});
    if (it == held.end()) return;
    llvm::SmallVector<Node, 2> waiting = std::move(it->second);
    held.erase(it);
    for (Node d : waiting) add(d, l);
}

bool Solver::recheckHeld() {
    llvm::SmallVector<std::pair<unsigned, Loc>, 8> now;
    for (auto &[key, waiting] : held) {
        filterKnown[key.first].reset(key.second);
        if (passes(key.first, key.second)) now.push_back(key);
    }
    for (auto &key : now) {
        for (Node d : held[key]) add(d, key.second);
        held.erase(key);
    }
    return !now.empty();
}

void Solver::onLocation(Node ptr, std::function<void(Loc)> f) {
    Constraint c{Kind::Callback, ptr, kNone};
    c.callback = callbacks.size();
    callbacks.push_back(std::move(f));
    addConstraint(ptr, c);
}

llvm::SmallVector<Loc, 8> Solver::fieldsIn(Object o, uint64_t from, uint64_t to) {
    llvm::SmallVector<Loc, 8> out;
    const ObjectData &ob = objects[o];
    if (ob.collapsed) {
        out.push_back(ob.fields.front().second);
        return out;
    }
    auto it = std::lower_bound(ob.fields.begin(), ob.fields.end(), from,
                               [](const std::pair<uint64_t, Loc> &f, uint64_t v) { return f.first < v; });
    // The field that holds the first byte, when the range starts inside it.
    if (it != ob.fields.begin() && (it == ob.fields.end() || it->first > from)) --it;
    for (; it != ob.fields.end() && it->first < to; ++it) out.push_back(it->second);
    return out;
}

llvm::SmallVector<uint64_t, 4> Solver::startsOf(Loc l) {
    // The offsets at which the bytes a location stands for begin: one per
    // element of an array whose elements are one. An object of no known
    // extent repeats its offsets, so the location's own one stands for all;
    // a large object is not scanned (empty: unknown).
    const Object o = objectOf(l);
    const uint64_t size = objects[o].size;
    if (!size || isCollapsed(o)) return {offsetOf(l)};
    if (size > kScanBytes) return {};
    auto [it, fresh] = starts.try_emplace(l);
    if (!fresh) return it->second;
    llvm::SmallVector<uint64_t, 4> out;
    for (uint64_t r = 0; r < size; ++r)
        if (location(o, int64_t(r)) == l && (r == 0 || location(o, int64_t(r) - 1) != l)) out.push_back(r);
    return starts[l] = out;
}

llvm::SmallVector<Loc, 8> Solver::bytesFrom(Loc l, uint64_t length) {
    // Each byte by its offset, after the layout's normalisation, so that a
    // location standing for several offsets (an array's elements) is found
    // at each, from each of the offsets the location itself stands for (a
    // pointer to an element of unknown index); a long run, or one to the
    // end of an object of no known extent, is every location of the object.
    const Object o = objectOf(l);
    const uint64_t size = objects[o].size;
    llvm::SmallVector<uint64_t, 4> from = startsOf(l);
    if (from.empty() || isCollapsed(o)) return fieldsIn(o, 0, UINT64_MAX);
    llvm::SmallVector<Loc, 8> out;
    uint64_t steps = 0;
    for (uint64_t off : from) {
        const uint64_t n = length ? length : (size > off ? size - off : 0);
        if (!n || n > 4096 || (steps += n) > kScanBytes) return fieldsIn(o, 0, UINT64_MAX);
        for (uint64_t k = 0; k < n; ++k) {
            if (overBudget()) return out;  // solving stops; the sets are incomplete
            ++counts.scanned;
            const Loc x = location(o, int64_t(off + k));
            if (x == kNone) break;
            if (!llvm::is_contained(out, x)) out.push_back(x);
        }
    }
    return out;
}

void Solver::copyPair(Loc dst, Loc src, uint64_t length) {
    ++counts.scanned;
    const Object od = objectOf(dst), os = objectOf(src);
    if (dst != anything && isReadOnly(od)) return;
    if (src != anything && objects[os].table) return;  // a table is read only by the ABI's reads
    if (src == anything) {
        // Bytes from anywhere: the destination's fields may hold anything.
        for (Loc t : bytesFrom(dst, length)) add(contents(t), anything);
        return;
    }
    if (dst == anything) {
        storedAnywhere = true;
        for (Loc x : bytesFrom(src, length)) edge(contents(x), contents(anything));
        for (Node l : loads) edge(contents(anything), l);
        return;
    }
    if (isCollapsed(os) || (objects[os].fields.size() == 1 && !objects[os].size)) {
        // One location: any of its bytes may land in any location copied
        // into.
        const Loc x = firstLocation(os);
        for (Loc t : bytesFrom(dst, length)) edge(contents(x), contents(t));
        return;
    }
    // Each byte copied, s + k of the source to d + k of the destination,
    // goes from the location that holds it to the one that receives it.
    // Both are found by their offsets, after the layouts' normalisation, so
    // that a location standing for several offsets (an array's elements, a
    // heap object's) gives and receives at each one, whatever the two
    // layouts are; and the copy starts at each offset either end stands for
    // (a pointer to an element of unknown index), so that it may run on
    // from any element to the end of the object. A run of more than 4096
    // bytes, one to the end of a source of no known extent, or one too long
    // to follow takes every location of the source to every one of the
    // destination.
    const uint64_t size = objects[os].size;
    llvm::SmallVector<uint64_t, 4> from = startsOf(src), to = startsOf(dst);
    auto everything = [&]() {
        for (Loc x : fieldsIn(os, 0, UINT64_MAX))
            for (Loc t : fieldsIn(od, 0, UINT64_MAX)) {
                if (overBudget()) return;
                ++counts.scanned;
                edge(contents(x), contents(t));
            }
    };
    if (from.empty() || to.empty()) return everything();
    uint64_t steps = 0;
    for (uint64_t s0 : from) {
        const uint64_t n = length ? length : (size > s0 ? size - s0 : 0);
        if (!n || n > 4096 || (steps += n * to.size()) > kScanBytes) return everything();
    }
    for (uint64_t s0 : from)
        for (uint64_t d0 : to) {
            const uint64_t n = length ? length : size - s0;
            Loc lastFrom = kNone, lastTo = kNone;
            for (uint64_t k = 0; k < n; ++k) {
                if (overBudget()) return;
                ++counts.scanned;
                const Loc x = location(os, int64_t(s0 + k));
                if (x == kNone) break;  // past the source's end
                Loc t = location(od, int64_t(d0 + k));
                if (t == kNone) {
                    stepOut(od);
                    t = firstLocation(od);
                }
                if (x == lastFrom && t == lastTo) continue;
                lastFrom = x;
                lastTo = t;
                edge(contents(x), contents(t));
            }
        }
}

void Solver::apply(const Constraint &c, Loc l) {
    applying = c.site;
    switch (c.kind) {
    case Kind::Load:
        if (l == anything) return add(c.other, anything);
        if (!c.abi && objects[objectOf(l)].table) return;
        return edge(contents(l), c.other);
    case Kind::Store:
        if (l == anything) {
            storedAnywhere = true;
            edge(c.other, contents(anything));
            for (Node d : loads) edge(contents(anything), d);
            return;
        }
        if (isReadOnly(objectOf(l))) return;
        return edge(c.other, contents(l));
    case Kind::Field: {
        if (l == anything) return add(c.other, anything);
        const Object o = objectOf(l);
        if (isCollapsed(o)) return add(c.other, firstLocation(o));
        Loc t = location(o, int64_t(offsetOf(l)) + c.offset);
        if (t == kNone) {
            stepOut(o);
            t = firstLocation(o);
        }
        return add(c.other, t);
    }
    case Kind::FieldAnywhere:
        if (l == anything) return add(c.other, anything);
        reason = "a step of no known offset (an integer made a pointer, an incomplete record)";
        collapse(objectOf(l));
        reason = "the client";
        return add(c.other, firstLocation(objectOf(l)));
    case Kind::Stride:
    case Kind::ByteStride:
    case Kind::ByteWalk: {
        if (l == anything) return add(c.other, anything);
        const Object o = objectOf(l);
        const ObjectData &ob = objects[o];
        if (ob.collapsed) return add(c.other, firstLocation(o));
        auto [begin, end] = ob.layout.spread ? ob.layout.spread(offsetOf(l)) : std::pair<uint64_t, uint64_t>{0, 0};
        if (begin < end) {
            // An array whose elements are apart: anywhere a move along it
            // reaches.
            for (Loc x : fieldsIn(o, begin, end)) add(c.other, x);
            return;
        }
        // An array whose elements are one: a typed pointer stays at its
        // element, which the copy edge carries; a byte pointer may be at any
        // byte of the object.
        if (c.kind == Kind::Stride) return;
        // A byte pointer the client has not seen made from a pointer to
        // another type walks the object it is in: any of its locations.
        if (c.kind == Kind::ByteWalk) {
            for (Loc x : fieldsIn(o, 0, UINT64_MAX)) add(c.other, x);
            return;
        }
        reason = "a byte pointer's stride, from a pointer the module reinterprets, outside storage of bytes";
        collapse(o);
        reason = "the client";
        return add(c.other, firstLocation(o));
    }
    case Kind::ByteStep: {
        if (l == anything) return add(c.other, anything);
        const Object o = objectOf(l);
        if (isCollapsed(o)) return add(c.other, firstLocation(o));
        // A byte pointer may be at any byte its location stands for, from
        // each offset the location begins at (startsOf), or just past it: a
        // typed pointer one past an array's end stays at the array's
        // location ([expr.add]), and one past the object's end at its last. Moved by the
        // constant, the whole range of positions lands in one location of
        // the object: the pointer is at that location. When the result is
        // no more than a pointer to an empty class, which reaches no byte
        // through a member (ClangIR's address of a [[no_unique_address]]
        // member), it may land in several, and is at each. A range wholly
        // before the object or past its end is undefined behaviour and adds
        // nothing. Otherwise (a range partly outside the object, or across
        // locations for any other pointer, in storage of bytes or an array
        // whose elements are apart, a location whose bytes are not
        // followed) the byte pointer moves as by an amount not known: it
        // walks the object, or collapses it when the function made it from
        // a pointer to another type.
        const ObjectData &ob = objects[o];
        const uint64_t size = ob.size;
        auto unknown = [&]() {
            if (c.reinterpreting) {
                reason = "a byte pointer's stride, from a pointer the module reinterprets, outside storage of bytes";
                collapse(o);
                reason = "the client";
                return add(c.other, firstLocation(o));
            }
            for (Loc x : fieldsIn(o, 0, UINT64_MAX)) add(c.other, x);
        };
        if (ob.layout.spread) {
            auto [begin, end] = ob.layout.spread(offsetOf(l));
            if (begin < end) {
                for (Loc x : fieldsIn(o, begin, end)) add(c.other, x);
                return;
            }
        }
        const llvm::SmallVector<uint64_t, 4> from = startsOf(l);
        if (from.empty()) return unknown();
        llvm::SmallVector<Loc, 4> to;
        bool inside = false;
        for (uint64_t r : from) {
            // The run of bytes the location stands for from r.
            uint64_t e = r;
            for (;; ++e) {
                if (size && e >= size) break;
                if (e - r >= 4096) return unknown();
                if (location(o, int64_t(e)) != l) break;
            }
            const int64_t lo = int64_t(r) + c.offset, hi = int64_t(e) + 1 + c.offset;
            const int64_t inLo = std::max<int64_t>(lo, 0), inHi = size ? std::min<int64_t>(hi, int64_t(size) + 1) : hi;
            if (inLo >= inHi) continue;  // wholly outside the object
            inside = true;
            if (inLo != lo || inHi != hi) return unknown();
            Loc one = kNone;
            for (int64_t t = lo; t < hi; ++t) {
                const Loc x = location(o, size && uint64_t(t) == size ? int64_t(size) - 1 : t);
                if (x == kNone) return unknown();
                if (one == kNone) one = x;
                if (x == one) continue;
                if (!c.toEmpty) return unknown();
                if (!llvm::is_contained(to, x)) to.push_back(x);
            }
            if (!llvm::is_contained(to, one)) to.push_back(one);
        }
        for (Loc x : to) add(c.other, x);
        // The object's first location stands for all of it once the object
        // collapses, and a pointer that reaches it then is not stepped
        // again: it holds the object's start for that.
        if (!inside && l == firstLocation(o)) add(c.other, l);
        return;
    }
    case Kind::LoadRange:
        if (l == anything) return add(c.other, anything);
        if (!c.abi && objects[objectOf(l)].table) return;
        for (Loc x : bytesFrom(l, c.length)) edge(contents(x), c.other);
        return;
    case Kind::StoreRange:
        if (l == anything) {
            storedAnywhere = true;
            edge(c.other, contents(anything));
            for (Node d : loads) edge(contents(anything), d);
            return;
        }
        if (isReadOnly(objectOf(l))) return;
        for (Loc x : bytesFrom(l, c.length)) edge(c.other, contents(x));
        return;
    case Kind::CopyDst:
    case Kind::CopySrc: {
        // Each pair once, when the later of its two ends is passed on: this
        // end's location with what the other end has passed on so far (the
        // other end, passing on its own later, finds this one passed on).
        llvm::SmallVector<Loc, 16> others;
        for (Loc o : done[find(c.other)]) others.push_back(o);
        for (Loc o : others) {
            // A copy may pair one location with thousands: the budget is
            // asked after each pair, so that one copy cannot run far past it.
            if (overBudget()) return;
            const Loc dst = c.kind == Kind::CopyDst ? l : o, src = c.kind == Kind::CopyDst ? o : l;
            copyPair(dst, src, c.length);
        }
        return;
    }
    case Kind::Callback:
        return callbacks[c.callback](l);
    case Kind::Filter:
        if (l == anything || passes(c.callback, l)) return add(c.other, l);
        held[{c.callback, l}].push_back(c.other);
        return;
    }
}

void Solver::merge(Node keep, Node gone) {
    keep = find(keep);
    gone = find(gone);
    if (keep == gone) return;
    rep[gone] = keep;
    ++counts.merged;
    pts[keep] |= pts[gone];
    if (pts[keep].test(anything)) {
        pts[keep].clear();
        pts[keep].set(anything);
        done[keep].clear();
    } else {
        // Each side's constraints and successors have seen what that side
        // passed on; each now gets what only the other side passed on
        // (later, from the solving loop), and the merged node has passed on
        // both. A successor of both sides has had both.
        LocSet onlyGone = done[gone], onlyKeep = done[keep];
        onlyGone.intersectWithComplement(done[keep]);
        onlyKeep.intersectWithComplement(done[gone]);
        if (!onlyGone.empty()) {
            Pending p{std::vector<unsigned>(cons[keep].begin(), cons[keep].end()), {}, std::move(onlyGone)};
            for (Node s : succ[keep])
                if (!succSet[gone].contains(s)) p.succs.push_back(s);
            pending.push_back(std::move(p));
        }
        if (!onlyKeep.empty()) {
            Pending p{std::vector<unsigned>(cons[gone].begin(), cons[gone].end()), {}, std::move(onlyKeep)};
            for (Node s : succ[gone])
                if (!succSet[keep].contains(s)) p.succs.push_back(s);
            pending.push_back(std::move(p));
        }
        done[keep] |= done[gone];
    }
    for (Node s : succ[gone])
        if (succSet[keep].insert(s).second) succ[keep].push_back(s);
    cons[keep].append(cons[gone].begin(), cons[gone].end());
    pts[gone].clear();
    done[gone].clear();
    succ[gone].clear();
    succSet[gone].clear();
    cons[gone].clear();
    push(keep);
}

// Lazy cycle detection: the edge n -> s left both with the same set, which
// a cycle of copy edges through them would; a depth-first search from s
// for n finds one, and its nodes are merged into n. Each edge is searched
// from once.
void Solver::detectCycle(Node n, Node s) {
    if (!cycleChecked.insert({n, s}).second) return;
    ++counts.cycleSearches;
    llvm::DenseMap<Node, Node> parent;
    llvm::SmallVector<Node, 64> stack{s};
    parent[s] = s;
    unsigned steps = 0;
    while (!stack.empty() && steps < options.cycleSearchSteps) {
        const Node x = stack.pop_back_val();
        ++steps;
        for (Node y0 : llvm::SmallVector<Node, 4>(succ[x].begin(), succ[x].end())) {
            const Node y = find(y0);
            if (y == n) {
                llvm::SmallVector<Node, 16> cycle;
                for (Node z = x;; z = parent[z]) {
                    cycle.push_back(z);
                    if (z == s) break;
                }
                for (Node z : cycle) merge(n, z);
                return;
            }
            if (parent.try_emplace(y, x).second) stack.push_back(y);
        }
    }
}

void Solver::drainPending() {
    while (!pending.empty() && !halted && !overBudget()) {
        Pending p = std::move(pending.back());
        pending.pop_back();
        for (unsigned id : p.cons) {
            const Constraint c = constraints[id];
            for (Loc l : p.locs) {
                if (overBudget()) return;
                ++counts.applied;
                apply(c, l);
            }
        }
        for (Node s0 : p.succs) {
            const Node s = find(s0);
            if (pts[s].test(anything)) continue;
            if (overBudget()) return;
            counts.propagated += p.locs.count();
            if (pts[s] |= p.locs) push(s);
        }
    }
}

void Solver::solve() {
    solveSets();
    // Work done past the budget by the last step taken counts as spent,
    // however that step ended, so that a solution is complete only if it
    // was reached within the budget.
    overBudget();
}

void Solver::solveSets() {
    while ((!work.empty() || !pending.empty()) && !halted && !overBudget()) {
        drainPending();
        if (work.empty() || halted) continue;
        if (stopNode != kNone && pts[find(stopNode)].test(anything)) {
            halted = true;
            break;
        }
        const Node n0 = work.back();
        work.pop_back();
        queued[n0] = false;
        const Node n = find(n0);
        if (n != n0) {
            push(n);
            continue;
        }
        if (options.maxSetSize && !pts[n].test(anything) && pts[n].count() > options.maxSetSize) widen(n, true);
        LocSet delta = pts[n];
        delta.intersectWithComplement(done[n]);
        if (delta.empty()) continue;
        done[n] |= delta;
        // n's successors now: applying a constraint may merge n into
        // another node (a collapse), and the merged node takes what n has
        // passed on for passed on, so n's own successors get the delta
        // here, merged or not.
        const llvm::SmallVector<Node, 4> succs(succ[n].begin(), succ[n].end());
        for (unsigned id : llvm::SmallVector<unsigned, 4>(cons[n].begin(), cons[n].end())) {
            const Constraint c = constraints[id];
            for (Loc l : delta) {
                if (overBudget()) return;
                ++counts.applied;
                apply(c, l);
            }
        }
        for (Node s0 : succs) {
            const Node s = find(s0);
            if (s == find(n)) continue;
            if (delta.test(anything)) {
                widening = n;
                widen(s);
                widening = kNone;
                continue;
            }
            if (pts[s].test(anything)) continue;
            if (overBudget()) return;
            // Only an edge that brought s nothing new may close a cycle with
            // n's set: the full comparison is made for those alone.
            counts.propagated += delta.count();
            if (pts[s] |= delta) push(s);
            else if (find(n) == n && pts[s] == pts[n]) detectCycle(n, s);
        }
    }
}

LocSet Solver::holds(Loc l) {
    LocSet out = pts[find(contents(l))];
    if (storedAnywhere) out |= pts[find(contents(anything))];
    return out;
}

Stats Solver::stats() const {
    Stats s = counts;
    s.locations = locations.size();
    for (Node n = 0; n < rep.size(); ++n)
        if (rep[n] == n && pts[n].test(anything)) ++s.anywhere;
    return s;
}
