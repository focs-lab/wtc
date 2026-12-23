#pragma once

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

namespace mlir::wtc {

// Whether the text of some assembly names a symbol: holds its name as a
// word, by the assembler's idea of one. A C++ variable at namespace scope
// has its plain name for a symbol, so `fence` is one, and `lfence` does not
// name it.
inline bool assemblyNames(llvm::StringRef text, llvm::StringRef symbol) {
    auto word = [](char c) { return llvm::isAlnum(c) || c == '_' || c == '.' || c == '$'; };
    for (size_t at = text.find(symbol); at != llvm::StringRef::npos; at = text.find(symbol, at + 1)) {
        const size_t end = at + symbol.size();
        if ((at == 0 || !word(text[at - 1])) && (end == text.size() || !word(text[end]))) return true;
    }
    return false;
}

} // namespace mlir::wtc
