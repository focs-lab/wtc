#include "WTC/Transforms/LiftNames.h"

#include "llvm/ADT/SmallVector.h"

using namespace llvm;

namespace {

bool wordChar(char c) { return isAlnum(c) || c == '_' || c == '$' || c == '~'; }

// One reading of a name, left to right. What it does not expect it copies.
class Speller {
public:
    explicit Speller(StringRef in) : in(in) {}
    std::string run() {
        while (at < in.size()) type();
        return std::move(out);
    }

private:
    StringRef in;
    size_t at = 0;
    std::string out;

    char peek(size_t n = 0) const { return at + n < in.size() ? in[at + n] : '\0'; }

    // A type, or whatever stands where one may: words, names, template
    // arguments, up to what ends it (`,` `>` `(` `)` `*` `&` `[`), with its
    // const and volatile moved behind it.
    void type() {
        std::string base;
        bool isConst = false, isVolatile = false;
        std::swap(base, out);  // collect into `out`, put back at the end
        while (at < in.size()) {
            const char c = peek();
            if (c == ' ') {
                ++at;
            } else if (c == '\'' && character()) {
            } else if (isDigit(c)) {
                number();
            } else if (wordChar(c)) {
                const size_t from = at;
                while (at < in.size() && wordChar(peek())) ++at;
                const StringRef w = in.slice(from, at);
                if (w == "const") isConst = true;
                else if (w == "volatile") isVolatile = true;
                else out += w.str();
                if (w == "operator") symbol();
            } else if (c == ':') {
                out += in[at++];
            } else if (c == '<') {
                out += in[at++];
                arguments();
            } else {
                break;
            }
        }
        std::swap(base, out);
        out += base;
        if (isConst) out += "const";
        if (isVolatile) out += "volatile";
        if (at < in.size()) out += in[at++];  // what ended it
    }

    // Between < and its >, which it copies.
    void arguments() {
        unsigned round = 0;
        while (at < in.size()) {
            const size_t before = out.size();
            type();
            if (out.size() == before) continue;
            const char end = out.back();
            if (end == '(' || end == '[') ++round;
            else if ((end == ')' || end == ']') && round) --round;
            else if (end == '>' && !(out.size() > 1 && out[out.size() - 2] == '-') && !round) return;
        }
    }

    // After `operator`: its symbol, which is no bracket.
    void symbol() {
        while (peek() == ' ') ++at;
        static const char *const symbols[] = {"<=>", "<<=", ">>=", "->*", "()", "[]", "<<", ">>", "->", "<=", ">=", "<", ">"};
        for (StringRef s : symbols)
            if (in.substr(at).starts_with(s)) {
                out += s.str();
                at += s.size();
                return;
            }
    }

    void number() {
        while (at < in.size() && (isAlnum(peek()) || (peek() == '.' && isDigit(peek(1))))) out += toLower(in[at++]);
    }

    // 'c', '\\n', '\\x41': as the demangler has it.
    bool character() {
        size_t i = at + 1;
        int value = -1;
        if (i < in.size() && in[i] == '\\') {
            // The attribute's text may have the backslash doubled.
            while (i < in.size() && in[i] == '\\' && i + 1 < in.size() && in[i + 1] == '\\') ++i;
            ++i;
            const char e = i < in.size() ? in[i] : '\0';
            const char *from = "nrtabfv0\\'\"", *to = "\n\r\t\a\b\f\v\0\\'\"";
            if (e == 'x') {
                size_t j = i + 1;
                while (j < in.size() && isHexDigit(in[j])) ++j;
                if (in.slice(i + 1, j).getAsInteger(16, value)) return false;
                i = j;
            } else if (const char *k = e ? strchr(from, e) : nullptr) {
                value = to[k - from];
                ++i;
            } else {
                return false;
            }
        } else if (i < in.size()) {
            value = static_cast<unsigned char>(in[i++]);
        }
        if (value < 0 || i >= in.size() || in[i] != '\'') return false;
        out += "(char)" + std::to_string(static_cast<signed char>(value));
        at = i + 1;
        return true;
    }
};

}  // namespace

std::string mlir::wtc::squashSpaces(StringRef x) { return Speller(x).run(); }

std::string mlir::wtc::classKey(cir::RecordType r) {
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

bool mlir::wtc::spelledApart(StringRef d) {
    for (size_t i = 0; i + 1 < d.size(); ++i) {
        // (Enum)1 -- not (char)97, which squashSpaces makes of 'a'.
        if (d[i] == ')' && (isDigit(d[i + 1]) || (d[i + 1] == '-' && i + 2 < d.size() && isDigit(d[i + 2])))) {
            const size_t open = d.rfind('(', i);
            const StringRef t = open == StringRef::npos ? StringRef() : d.slice(open + 1, i);
            if (t != "char") return true;
        }
        // <&f(int)...>, <0x1.8p+0>
        if ((d[i] == '<' || d[i] == ',' || d[i] == ' ') && d[i + 1] == '&') return true;
        if (d[i] == '0' && d[i + 1] == 'x') return true;
    }
    return false;
}
