// wtc-link: several CIR modules, one per translation unit, linked into one,
// as the system linker links their objects, so that the analyses see the
// whole program (docs/lifting.md, "Several files").
//
//   wtc-link a.cir b.cir ... -o all.cir
//
// What the link keeps is what each unit means compiled apart:
//
//   - a symbol of internal linkage (a static function or variable, a
//     string literal, a function-local static of C, what an anonymous
//     namespace holds) is the unit's own: where its name is taken by a
//     symbol of another unit, or by another unit's own, it is renamed,
//     name.uN for unit N, in every use in its unit. A header's static, or
//     two files' `static int x;`, stays one object per file;
//   - a symbol of external linkage is one symbol for the program: its one
//     strong definition is kept, or else the first of its weak, common or
//     inline (linkonce) definitions, as the linker keeps one copy of an
//     inline function; declarations go. Two strong definitions are an
//     error, as they are for the linker;
//   - a record type is the program's when every unit that defines its name
//     defines it the same; one that a unit defines otherwise (C's struct
//     tags are the unit's own) is renamed for that unit, as are the
//     records that hold it. So is one that is the unit's own although it
//     looks the same: a class in an unnamed namespace, and a queue of such
//     a class or of a static function's local one, whose members are the
//     unit's (ownRecords);
//   - the module's record layouts are merged, and its constructors and
//     destructors (cir.global_ctors, cir.global_dtors) are concatenated in
//     the order of the units.

#include "WTC/AssemblyNames.h"
#include "WTC/WTCDialect.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/InitAllDialects.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Support/FileUtilities.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace mlir;

namespace {

llvm::cl::list<std::string> inputs(llvm::cl::Positional, llvm::cl::OneOrMore, llvm::cl::desc("<input.cir>..."));
// A unit that only supplies the lifted runtime's instantiations: compiled
// from the runtime's header and a file of the program's, it keeps only
// what the program's own units do not define, runs none of their
// initialisers, and must mean the program's types as they do.
llvm::cl::list<std::string> runtimeInputs("runtime", llvm::cl::desc("A unit of the lifted runtime's instantiations"));
llvm::cl::opt<std::string> output("o", llvm::cl::desc("Output file"), llvm::cl::init("-"));

void registerDialects(DialectRegistry &registry) {
    registerAllDialects(registry);
    registry.insert<cir::CIRDialect, mlir::wtc::WTCDialect>();
}

int fail(const llvm::Twine &why) {
    llvm::errs() << "wtc-link: " << why << "\n";
    return 1;
}

// The front end names a record without a name of its own "anon.N", N
// counted per unit: the same anonymous struct of a header is anon.0 in one
// unit and anon.1 in another.
bool isAnonymous(StringRef name) { return name.starts_with("anon."); }

std::string structureOf(cir::RecordType r, unsigned depth = 0);

// A type as the link compares it: a named record by its name, wherever it
// is (behind a pointer, in an array or a function's signature: a pointer
// to a struct one file completes and another only declares is one type),
// an anonymous one by its structure.
std::string keyOf(Type t, unsigned depth) {
    if (auto r = dyn_cast<cir::RecordType>(t)) {
        if (r.getName() && !isAnonymous(r.getName().getValue())) return "\"" + r.getName().getValue().str() + "\"";
        return depth < 32 ? structureOf(r, depth + 1) : std::string("?");
    }
    if (auto p = dyn_cast<cir::PointerType>(t)) return "ptr<" + keyOf(p.getPointee(), depth + 1) + ">";
    if (auto a = dyn_cast<cir::ArrayType>(t))
        return "array<" + std::to_string(a.getSize()) + " x " + keyOf(a.getElementType(), depth + 1) + ">";
    if (auto f = dyn_cast<cir::FuncType>(t)) {
        std::string k = "func(";
        for (Type in : f.getInputs()) k += keyOf(in, depth + 1) + ",";
        k += f.isVarArg() ? "...)->" : ")->";
        return k + keyOf(f.getReturnType(), depth + 1);
    }
    std::string s;
    llvm::raw_string_ostream os(s);
    os << t;
    return s;
}

// A record's structure: its kind and members, a named member record by its
// name (its own structure is compared on its own), an anonymous one by its
// structure, which is all that identifies it.
std::string structureOf(cir::RecordType r, unsigned depth) {
    std::string s;
    llvm::raw_string_ostream os(s);
    os << (r.getPacked() ? "packed " : "") << (r.getPadded() ? "padded " : "") << (r.isUnion() ? "union" : "struct")
       << (r.isIncomplete() ? " incomplete" : "") << " {";
    for (Type mt : r.getMembers()) os << keyOf(mt, depth) << ", ";
    os << "}";
    return s;
}

// The records that are the unit's own whatever they look like: two of one name
// and structure may have different constructors. A class in an unnamed
// namespace says so in its name. A local class of a static function does not,
// but the members of a queue of it are of internal linkage.
std::set<std::string> ownRecords(ModuleOp m, const std::map<std::string, std::string> &records) {
    std::set<std::string> own;
    for (auto &[name, shape] : records)
        if (StringRef(name).contains("(anonymous namespace)")) own.insert(name);
    for (cir::FuncOp f : m.getOps<cir::FuncOp>()) {
        if (!cir::isLocalLinkage(f.getLinkage()) || !f.getSymName().starts_with("_ZN3wtc5queueI")) continue;
        for (Type t : f.getArgumentTypes())
            if (auto p = dyn_cast<cir::PointerType>(t))
                if (auto r = dyn_cast<cir::RecordType>(p.getPointee()); r && r.getName() && r.getName().getValue().starts_with("wtc::queue<"))
                    own.insert(r.getName().getValue().str());
    }
    return own;
}

// The complete records a module defines, by name, with their structure.
std::map<std::string, std::string> recordsOf(ModuleOp m) {
    std::map<std::string, std::string> out;
    llvm::DenseSet<Type> seen;  // each type read once, however many values have it
    auto note = [&](Type t) {
        if (!seen.insert(t).second) return;
        t.walk([&](cir::RecordType r) {
            if (!r.getName() || r.isIncomplete()) return;
            out.emplace(r.getName().getValue().str(), structureOf(r));
        });
    };
    m.walk([&](Operation *op) {
        for (Type t : op->getResultTypes()) note(t);
        for (Value v : op->getOperands()) note(v.getType());
        for (Region &r : op->getRegions())
            for (Block &b : r)
                for (BlockArgument a : b.getArguments()) note(a.getType());
        for (NamedAttribute a : op->getAttrs()) {
            a.getValue().walk([&](TypeAttr ta) { note(ta.getValue()); });
            if (auto ta = dyn_cast<TypeAttr>(a.getValue())) note(ta.getValue());
        }
    });
    return out;
}

// The text of a module with its records renamed, all at once (a rename may
// swap two names): a record's name appears in the printed form only as the
// quoted string after `!cir.struct<` or `!cir.union<` and the keywords that
// may follow them.
std::string renameRecords(StringRef text, const std::map<std::string, std::string> &rename) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    // The next of each, looked for again only once it is passed: unions are
    // rare, and one search for the next may read the rest of the text.
    size_t s1 = 0, s2 = 0;
    bool first = true;
    while (true) {
        if (first || (s1 != StringRef::npos && s1 < at)) s1 = text.find("!cir.struct<", at);
        if (first || (s2 != StringRef::npos && s2 < at)) s2 = text.find("!cir.union<", at);
        first = false;
        size_t s = std::min(s1, s2);
        if (s == StringRef::npos) break;
        size_t q = s + (s == s1 ? strlen("!cir.struct<") : strlen("!cir.union<"));
        // Keywords before the name: class, struct, union, packed.
        while (q < text.size() && llvm::isAlpha(text[q])) {
            size_t e = q;
            while (e < text.size() && llvm::isAlpha(text[e])) ++e;
            if (e < text.size() && text[e] == ' ') q = e + 1;
            else break;
        }
        if (q >= text.size() || text[q] != '"') {
            out += text.substr(at, q - at).str();
            at = q;
            continue;
        }
        size_t end = text.find('"', q + 1);
        if (end == StringRef::npos) break;
        out += text.substr(at, q + 1 - at).str();
        std::string name = text.substr(q + 1, end - q - 1).str();
        auto it = rename.find(name);
        out += it == rename.end() ? name : it->second;
        at = end;
    }
    out += text.substr(at).str();
    return out;
}

bool isLocal(Operation *op) {
    if (auto f = dyn_cast<cir::FuncOp>(op)) return cir::isLocalLinkage(f.getLinkage());
    if (auto g = dyn_cast<cir::GlobalOp>(op)) return cir::isLocalLinkage(g.getLinkage());
    return false;
}
bool defines(Operation *op) {
    if (auto f = dyn_cast<cir::FuncOp>(op)) return !f.getBody().empty() || f.getAliasee();
    if (auto g = dyn_cast<cir::GlobalOp>(op)) return !g.isDeclaration();
    return true;
}
// A definition another unit's may replace: weak, common, inline.
// How strongly a symbol defines its name, as the linker ranks them: a
// strong definition, then a weak, common or inline one, then one only
// available externally (an `extern template` instantiation, which is not
// emitted and stands for the one another file defines), then a
// declaration.
enum Rank { Declaration, Available, Replaceable, Strong };
cir::GlobalLinkageKind linkageOf(Operation *op) {
    if (auto f = dyn_cast<cir::FuncOp>(op)) return f.getLinkage();
    if (auto g = dyn_cast<cir::GlobalOp>(op)) return g.getLinkage();
    return cir::GlobalLinkageKind::ExternalLinkage;
}
Rank rankOf(Operation *op) {
    if (!defines(op)) return Declaration;
    const cir::GlobalLinkageKind k = linkageOf(op);
    if (k == cir::GlobalLinkageKind::AvailableExternallyLinkage) return Available;
    if (cir::isWeakForLinker(k)) return Replaceable;
    return Strong;
}

// The size a global's type takes, for common symbols of several sizes,
// of which the linker keeps the largest.
uint64_t sizeOf(cir::GlobalOp g) {
    Type t = g.getSymType();
    uint64_t n = 1;
    while (auto a = dyn_cast<cir::ArrayType>(t)) {
        n *= a.getSize();
        t = a.getElementType();
    }
    if (auto it = dyn_cast<cir::IntType>(t)) return n * it.getWidth();
    return n;
}

// A module's symbols by name, the first of each, as SymbolTable::
// lookupSymbolIn finds it by reading the whole module each time.
class Names {
public:
    explicit Names(ModuleOp m) {
        for (Operation &op : *m.getBody())
            if (auto s = SymbolTable::getSymbolName(&op)) ops.try_emplace(s, &op);
    }
    Operation *operator[](StringAttr n) const { return ops.lookup(n); }
    Operation *operator[](SymbolRefAttr r) const { return ops.lookup(r.getRootReference()); }

private:
    llvm::DenseMap<StringAttr, Operation *> ops;
};

}  // namespace

int main(int argc, char **argv) {
    llvm::InitLLVM init(argc, argv);
    llvm::cl::ParseCommandLineOptions(argc, argv, "Link CIR modules into one\n");

    // Each unit alone first: which record names the units define
    // differently, and so must keep apart.
    std::vector<std::string> files(inputs.begin(), inputs.end());
    std::vector<bool> isRuntime(files.size(), false);
    for (const std::string &r : runtimeInputs) {
        files.push_back(r);
        isRuntime.push_back(true);
    }
    std::vector<std::string> texts;
    for (const std::string &in : files) {
        auto buf = llvm::MemoryBuffer::getFileOrSTDIN(in);
        if (!buf) return fail("cannot read " + in);
        texts.push_back((*buf)->getBuffer().str());
    }
    std::vector<std::map<std::string, std::string>> renames(files.size());
    {
        struct Definition { std::string shape; size_t unit; };
        std::map<std::string, Definition> first;        // name -> the structure the first unit to define it gives it
        std::map<std::string, std::string> anonByShape;  // structure -> the name an anonymous record has in the link
        std::set<std::string> used;                      // record names taken in the link
        // Each unit is read in a context of its own, several at a time: up
        // to eight, since each holds its unit whole.
        std::vector<std::map<std::string, std::string>> records(files.size());
        std::vector<std::set<std::string>> owned(files.size());
        std::vector<char> parsed(files.size(), 0);
        {
            std::atomic<size_t> next{0};
            auto read = [&] {
                for (size_t i; (i = next.fetch_add(1)) < files.size();) {
                    DialectRegistry registry;
                    registerDialects(registry);
                    MLIRContext ctx(registry, MLIRContext::Threading::DISABLED);
                    ctx.loadAllAvailableDialects();
                    ParserConfig config(&ctx);
                    OwningOpRef<ModuleOp> m = parseSourceString<ModuleOp>(texts[i], config, files[i]);
                    if (!m) continue;
                    records[i] = recordsOf(*m);
                    owned[i] = ownRecords(*m, records[i]);
                    parsed[i] = 1;
                }
            };
            std::vector<std::thread> readers;
            const size_t many = std::min<size_t>({files.size(), 8, std::max(1u, std::thread::hardware_concurrency())});
            for (size_t t = 1; t < many; ++t) readers.emplace_back(read);
            read();
            for (std::thread &t : readers) t.join();
        }
        for (size_t i = 0; i < files.size(); ++i) {
            if (!parsed[i]) return fail("cannot parse " + files[i]);
            const std::map<std::string, std::string> &recs = records[i];
            // A named record another unit defines otherwise is this unit's
            // own, and so is a record that holds one.
            std::set<std::string> apart, own, shared;
            for (auto &[name, shape] : recs) {
                if (isAnonymous(name)) continue;
                auto [it, fresh] = first.emplace(name, Definition{shape, i});
                if (!fresh && it->second.shape == shape) (!isRuntime[i] && owned[i].count(name) ? own : shared).insert(name);
                if (!fresh && it->second.shape != shape) {
                    if (isRuntime[i])
                        return fail("the lifted runtime's unit defines " + name + " otherwise than the program's files "
                                    "(a #pragma or a macro of theirs changes it)");
                    apart.insert(name);
                }
            }
            for (bool grew = true; grew;) {
                grew = false;
                for (auto &[name, shape] : recs) {
                    if (isAnonymous(name) || apart.count(name)) continue;
                    for (const std::string &x : apart)
                        if (shape.find("\"" + x + "\"") != std::string::npos) {
                            apart.insert(name);
                            grew = true;
                            break;
                        }
                }
            }
            // One of the unit's own that looks the same is kept apart as well,
            // but not where a record of the program's holds it, a header's
            // class with a member of an unnamed namespace's: that is one type,
            // and what it holds has the name it has in the first unit.
            for (std::vector<std::string> work(shared.begin(), shared.end()); !work.empty();) {
                const std::string holder = std::move(work.back());
                work.pop_back();
                if (apart.count(holder)) continue;
                for (auto it = own.begin(); it != own.end();) {
                    if (recs.at(holder).find("\"" + *it + "\"") == std::string::npos) {
                        ++it;
                        continue;
                    }
                    const auto &before = renames[first.at(holder).unit];
                    if (auto to = before.find(*it); to != before.end()) renames[i][*it] = to->second;
                    work.push_back(*it);
                    it = own.erase(it);
                }
            }
            apart.insert(own.begin(), own.end());
            // An anonymous record takes the name of the same structure in
            // an earlier unit, or a name of its own.
            for (auto &[name, shape] : recs) {
                if (!isAnonymous(name)) continue;
                const bool holdsApart = llvm::any_of(
                    apart, [&](const std::string &x) { return shape.find("\"" + x + "\"") != std::string::npos; });
                if (holdsApart) {
                    std::string own = name + ".u" + std::to_string(i);
                    renames[i][name] = own;
                    used.insert(own);
                    continue;
                }
                auto [it, fresh] = anonByShape.emplace(shape, name);
                if (fresh && used.count(name)) {
                    std::string own = name + ".u" + std::to_string(i);
                    it->second = own;
                }
                if (it->second != name) renames[i][name] = it->second;
                used.insert(it->second);
            }
            for (const std::string &x : apart) renames[i][x] = x + ".u" + std::to_string(i);
            for (auto &[name, shape] : recs)
                if (!isAnonymous(name)) used.insert(renames[i].count(name) ? renames[i][name] : name);
            if (!renames[i].empty()) texts[i] = renameRecords(texts[i], renames[i]);
        }
    }

    DialectRegistry registry;
    registerDialects(registry);
    MLIRContext ctx(registry);
    ctx.loadAllAvailableDialects();
    ParserConfig config(&ctx);
    std::vector<OwningOpRef<ModuleOp>> units;
    for (size_t i = 0; i < files.size(); ++i) {
        units.push_back(parseSourceString<ModuleOp>(texts[i], config, files[i]));
        if (!units.back()) return fail("cannot parse " + files[i] + " with the units before it");
    }

    // Every name any unit uses, so that a renamed symbol takes a free one.
    llvm::StringSet<> taken;
    for (auto &m : units)
        for (Operation &op : *m->getBody())
            if (auto s = SymbolTable::getSymbolName(&op)) taken.insert(s.getValue());

    // The units' own symbols: the first of a name keeps it, unless an
    // external symbol of any unit has it; the others are renamed.
    llvm::StringSet<> external, kept;
    for (auto &m : units)
        for (Operation &op : *m->getBody())
            if (auto s = SymbolTable::getSymbolName(&op); s && !isLocal(&op)) external.insert(s.getValue());
    // A name a unit uses and does not define (an alias of a static the
    // front end did not emit) is external too: it is never bound to
    // another unit's own symbol.
    for (auto &m : units) {
        const Names names(*m);
        m->walk([&](Operation *op) {
            for (NamedAttribute a : op->getAttrs())
                a.getValue().walk([&](SymbolRefAttr r) {
                    if (!names[r]) external.insert(r.getRootReference().getValue());
                });
        });
    }
    for (size_t i = 0; i < units.size(); ++i) {
        ModuleOp m = *units[i];
        llvm::SmallVector<Operation *, 16> own;
        for (Operation &op : *m.getBody())
            if (SymbolTable::getSymbolName(&op) && isLocal(&op)) own.push_back(&op);
        // The names the unit's assembly mentions, by text.
        std::string asmText;
        m.walk([&](cir::InlineAsmOp a) {
            for (NamedAttribute x : a->getAttrs())
                if (auto str = dyn_cast<StringAttr>(x.getValue())) asmText += str.getValue().str() + "\n";
        });
        if (auto ma = m->getAttrOfType<ArrayAttr>("cir.module_asm"))
            for (Attribute x : ma)
                if (auto str = dyn_cast<StringAttr>(x)) asmText += str.getValue().str() + "\n";
        // All of the unit's at once: one pass over it.
        llvm::DenseMap<StringAttr, StringAttr> fresh;
        for (Operation *op : own) {
            const StringAttr old = SymbolTable::getSymbolName(op);
            StringRef name = old.getValue();
            if (!external.contains(name) && kept.insert(name).second) continue;
            if (mlir::wtc::assemblyNames(asmText, name))
                return fail(name + ", a static of " + files[i] + " that its assembly names, has the name of another "
                            "file's symbol; rename one of them");
            std::string free = (name + ".u" + llvm::Twine(i)).str();
            for (unsigned k = 2; taken.contains(free); ++k) free = (name + ".u" + llvm::Twine(i) + "." + llvm::Twine(k)).str();
            taken.insert(free);
            kept.insert(free);
            fresh[old] = StringAttr::get(&ctx, free);
            SymbolTable::setSymbolName(op, fresh[old]);
        }
        if (fresh.empty()) continue;
        AttrTypeReplacer uses;
        uses.addReplacement([&](SymbolRefAttr r) -> std::optional<std::pair<Attribute, WalkResult>> {
            if (StringAttr to = fresh.lookup(r.getRootReference()))
                return std::make_pair(Attribute(SymbolRefAttr::get(to, r.getNestedReferences())), WalkResult::skip());
            return std::make_pair(Attribute(r), WalkResult::skip());
        });
        for (Operation &op : *m.getBody()) uses.recursivelyReplaceElementsIn(&op, /*replaceAttrs=*/true, /*replaceLocs=*/false,
                                                                             /*replaceTypes=*/false);
        // The module's own attributes name its constructors and destructors
        // by their names.
        for (const char *list : {"cir.global_ctors", "cir.global_dtors"})
            if (auto a = m->getAttrOfType<ArrayAttr>(list)) {
                llvm::SmallVector<Attribute, 4> out;
                for (Attribute e : a) {
                    if (auto c = dyn_cast<cir::GlobalCtorAttr>(e)) {
                        if (StringAttr to = fresh.lookup(c.getName())) e = cir::GlobalCtorAttr::get(to, c.getPriority());
                    } else if (auto d = dyn_cast<cir::GlobalDtorAttr>(e)) {
                        if (StringAttr to = fresh.lookup(d.getName())) e = cir::GlobalDtorAttr::get(to, d.getPriority());
                    }
                    out.push_back(e);
                }
                m->setAttr(list, ArrayAttr::get(&ctx, out));
            }
    }

    // A global of appending linkage (llvm.used, llvm.compiler.used: what
    // [[gnu::used]] keeps) is one array for the program, the units' arrays
    // one after another, as the linker appends them; each symbol once.
    llvm::StringMap<cir::GlobalOp> appended;
    for (auto &m : units)
        for (cir::GlobalOp g : llvm::make_early_inc_range(m->getOps<cir::GlobalOp>())) {
            if (g.getLinkage() != cir::GlobalLinkageKind::AppendingLinkage) continue;
            auto [it, fresh] = appended.try_emplace(g.getSymName(), g);
            if (fresh) continue;
            cir::GlobalOp into = it->second;
            auto a = dyn_cast_or_null<cir::ConstArrayAttr>(into.getInitialValueAttr());
            auto b = dyn_cast_or_null<cir::ConstArrayAttr>(g.getInitialValueAttr());
            auto as = a ? dyn_cast<ArrayAttr>(a.getElts()) : ArrayAttr();
            auto bs = b ? dyn_cast<ArrayAttr>(b.getElts()) : ArrayAttr();
            if (!as || !bs) return fail("cannot append " + g.getSymName());
            llvm::SmallSetVector<Attribute, 8> all(as.begin(), as.end());
            all.insert(bs.begin(), bs.end());
            auto ty = cir::ArrayType::get(cast<cir::ArrayType>(into.getSymType()).getElementType(), all.size());
            into.setSymType(ty);
            into.setInitialValueAttr(cir::ConstArrayAttr::get(ty, ArrayAttr::get(&ctx, all.getArrayRef())));
            g.erase();
        }

    // One symbol for each external name: its strong definition, else its
    // first weak, common or inline one (the largest of common ones), else
    // its first available-externally one, else its first declaration.
    llvm::StringMap<Operation *> chosen;
    llvm::DenseMap<Operation *, size_t> unitOf;
    for (size_t i = 0; i < units.size(); ++i)
        for (Operation &op : *units[i]->getBody()) {
            auto s = SymbolTable::getSymbolName(&op);
            if (!s || isLocal(&op)) continue;
            unitOf[&op] = i;
            auto [it, fresh] = chosen.try_emplace(s.getValue(), &op);
            if (fresh) continue;
            Operation *have = it->second;
            const Rank h = rankOf(have), r = rankOf(&op);
            // The runtime's unit supplies only what the program's files do
            // not define.
            if (isRuntime[i] && !isRuntime[unitOf.lookup(have)]) {
                if (h == Declaration && r != Declaration) it->second = &op;
                continue;
            }
            if (h == Strong && r == Strong) return fail("multiple definition of " + s.getValue());
            bool take = r > h;
            if (r == h && linkageOf(&op) == cir::GlobalLinkageKind::CommonLinkage) {
                auto a = dyn_cast<cir::GlobalOp>(have), b = dyn_cast<cir::GlobalOp>(&op);
                take = a && b && sizeOf(b) > sizeOf(a);
            }
            if (take) it->second = &op;
        }

    // A unit's dynamic initialiser of a global defined inline in every unit
    // that uses it (an inline variable, a template's static member) runs
    // only in the unit whose definition is kept: the front end guards it
    // with no guard variable, and each unit's would run once more.
    for (size_t ui = 0; ui < units.size(); ++ui) {
        auto &m = units[ui];
        const Names names(*m);
        llvm::SmallPtrSet<Operation *, 4> dropped;
        for (cir::FuncOp f : m->getOps<cir::FuncOp>()) {
            if (!f.getSymName().starts_with("__cxx_global_var_init") || f.getBody().empty()) continue;
            cir::GetGlobalOp first;
            f.walk([&](cir::GetGlobalOp g) {
                if (!first && isa_and_nonnull<cir::GlobalOp>(names[g.getNameAttr()])) first = g;
            });
            if (!first) continue;
            Operation *target = names[first.getNameAttr()];
            // The runtime's unit initialises nothing of the program's: its
            // copies of the program's globals are not the ones kept.
            if (isRuntime[ui]) {
                if (isLocal(target) || chosen.lookup(first.getName()) != target) dropped.insert(f);
                continue;
            }
            if (isLocal(target) || rankOf(target) != Replaceable) continue;
            if (chosen.lookup(first.getName()) != target) dropped.insert(f);
        }
        if (dropped.empty()) continue;
        llvm::SmallVector<Operation *, 4> calls;
        m->walk([&](cir::CallOp c) {
            if (auto callee = c.getCalleeAttr())
                if (Operation *g = names[callee]; g && dropped.contains(g)) calls.push_back(c);
        });
        for (Operation *c : calls) c->erase();
        for (const char *list : {"cir.global_ctors"})
            if (auto a = (*m)->getAttrOfType<ArrayAttr>(list)) {
                llvm::SmallVector<Attribute, 4> out;
                for (Attribute e : a) {
                    auto c = dyn_cast<cir::GlobalCtorAttr>(e);
                    Operation *g = c ? names[c.getName()] : nullptr;
                    if (!g || !dropped.contains(g)) out.push_back(e);
                }
                (*m)->setAttr(list, ArrayAttr::get(&ctx, out));
            }
        for (Operation *f : dropped) f->erase();
    }

    // The merge, in the order of the units; the attributes merged.
    ModuleOp into = *units[0];
    llvm::SmallVector<NamedAttribute, 8> layouts;
    llvm::SmallVector<Attribute, 8> ctors, dtors;
    llvm::SmallVector<Attribute, 4> asmLines;
    std::vector<Operation *> fromRuntime;
    for (size_t i = 0; i < units.size(); ++i) {
        ModuleOp m = *units[i];
        if (auto d = m->getAttrOfType<DictionaryAttr>("cir.record_layouts"))
            for (NamedAttribute a : d) {
                std::string key = a.getName().str();
                if (auto it = renames[i].find(key); it != renames[i].end()) key = it->second;
                if (llvm::none_of(layouts, [&](NamedAttribute x) { return x.getName() == key; }))
                    layouts.push_back(NamedAttribute(StringAttr::get(&ctx, key), a.getValue()));
            }
        // The runtime's unit initialises nothing and adds no assembly: its
        // initialisers and assembly are the program file's, compiled again.
        if (!isRuntime[i]) {
            if (auto a = m->getAttrOfType<ArrayAttr>("cir.global_ctors")) ctors.append(a.begin(), a.end());
            if (auto a = m->getAttrOfType<ArrayAttr>("cir.global_dtors")) dtors.append(a.begin(), a.end());
            if (auto a = m->getAttrOfType<ArrayAttr>("cir.module_asm")) asmLines.append(a.begin(), a.end());
        }
        if (i == 0) {
            for (Operation &op : llvm::make_early_inc_range(*m.getBody())) {
                auto s = SymbolTable::getSymbolName(&op);
                if (s && !isLocal(&op) && chosen.lookup(s.getValue()) != &op) op.erase();
            }
            continue;
        }
        for (Operation &op : llvm::make_early_inc_range(*m.getBody())) {
            auto s = SymbolTable::getSymbolName(&op);
            if (s && !isLocal(&op) && chosen.lookup(s.getValue()) != &op) {
                op.erase();
                continue;
            }
            if (isRuntime[i]) fromRuntime.push_back(&op);
            op.moveBefore(into.getBody(), into.getBody()->end());
        }
    }
    // Of the runtime's units, only the runtime itself (the functions the
    // shim annotates, wtc_*) and what it uses: the rest is the program
    // file's code compiled again, which the program's own unit has.
    if (!fromRuntime.empty()) {
        const Names names(into);
        llvm::DenseSet<Operation *> runtimeOps(fromRuntime.begin(), fromRuntime.end()), live;
        llvm::SmallVector<Operation *, 64> work;
        auto annotated = [](Operation *op) {
            auto f = dyn_cast<cir::FuncOp>(op);
            auto ann = f ? f.getAnnotationsAttr() : ArrayAttr();
            return ann && llvm::any_of(ann, [](Attribute a) {
                       auto an = dyn_cast<cir::AnnotationAttr>(a);
                       return an && an.getName().getValue().starts_with("wtc_");
                   });
        };
        for (Operation &op : *into.getBody())
            if (!runtimeOps.contains(&op) || annotated(&op))
                if (live.insert(&op).second) work.push_back(&op);
        while (!work.empty()) {
            Operation *op = work.pop_back_val();
            op->walk([&](Operation *inner) {
                for (NamedAttribute a : inner->getAttrs())
                    a.getValue().walk([&](SymbolRefAttr r) {
                        if (Operation *t = names[r])
                            if (live.insert(t).second) work.push_back(t);
                    });
            });
        }
        for (Operation *op : fromRuntime)
            if (!live.contains(op)) op->erase();
    }
    if (!layouts.empty()) into->setAttr("cir.record_layouts", DictionaryAttr::get(&ctx, layouts));
    if (!ctors.empty()) into->setAttr("cir.global_ctors", ArrayAttr::get(&ctx, ctors));
    if (!dtors.empty()) into->setAttr("cir.global_dtors", ArrayAttr::get(&ctx, dtors));
    into->setAttr("cir.module_asm", ArrayAttr::get(&ctx, asmLines));
    // An alias whose aliasee its file did not emit (the front end drops an
    // unused static an alias names) names nothing the link can bind: no
    // other file's symbol of that name is the one meant.
    const Names linked(into);
    for (cir::FuncOp f : into.getOps<cir::FuncOp>())
        if (auto a = f.getAliaseeAttr(); a && !linked[a])
            return fail(f.getSymName() + " is an alias of " + a.getValue() +
                        ", which its file does not define; compile that file with the definition kept");
    // A unit that declared a global with another type than the one kept
    // (`extern int t[];` for `int t[4];`, a common symbol of another size)
    // reads it as its own type: the address is taken as the kept type and
    // cast to the one the unit's code uses.
    {
        // The type a symbol's address has: a global's, or a function's (a
        // call through a declaration without a prototype, in C, names the
        // function as one taking anything).
        auto typeOf = [&](cir::GetGlobalOp g) -> Type {
            Operation *def = linked[g.getNameAttr()];
            if (auto gl = dyn_cast_or_null<cir::GlobalOp>(def)) return gl.getSymType();
            if (auto f = dyn_cast_or_null<cir::FuncOp>(def)) return f.getFunctionType();
            return Type();
        };
        llvm::SmallVector<cir::GetGlobalOp, 8> mismatched;
        into.walk([&](cir::GetGlobalOp g) {
            Type t = typeOf(g);
            auto pt = dyn_cast<cir::PointerType>(g.getType());
            if (t && pt && pt.getPointee() != t) mismatched.push_back(g);
        });
        for (cir::GetGlobalOp g : mismatched) {
            Type t = typeOf(g);
            Type want = g.getType();
            OpBuilder b(g->getContext());
            b.setInsertionPointAfter(g);
            g.getResult().setType(cir::PointerType::get(t));
            auto cast = cir::CastOp::create(b, g.getLoc(), want, cir::CastKind::bitcast, g.getResult());
            g.getResult().replaceAllUsesExcept(cast.getResult(), cast);
        }
    }
    // A chosen declaration was moved before the definition it names, or
    // erased in its favour: references resolve by name either way.
    if (failed(verify(into))) return fail("the linked module does not verify");

    std::string err;
    auto out = openOutputFile(output, &err);
    if (!out) return fail(err);
    OpPrintingFlags flags;
    flags.enableDebugInfo(true, false);
    into->print(out->os(), flags);
    out->os() << "\n";
    out->keep();
    return 0;
}
