// An element moved where an exception has nowhere to go.
//
// A pop hands the element out while the queue still holds its cell, and
// the bounded rings fill a cell whose turn is already taken: were the
// element's move to throw there, the element would be lost, or the
// operations behind it would wait for the cell for ever. Such a move ends
// the program. A `noexcept` around it says so, but ClangIR, which compiles
// these headers in a program built with wtc-cc, does not keep every such
// promise: an exception leaves a lambda declared noexcept once it is
// inlined, or is called from a template (seen with LLVM 1ebf89d8c5e6). So
// the end is written out here, for the types whose move may throw; for the
// others nothing is added.

#ifndef WTC_RUNTIME_ELEMENT_HPP
#define WTC_RUNTIME_ELEMENT_HPP

#include <exception>
#include <new>
#include <type_traits>
#include <utility>

namespace wtc::rt {

// out = std::move(e).
template <class T>
[[gnu::always_inline]] inline void move_out(T& out, T&& e) noexcept {
    if constexpr (std::is_nothrow_move_assignable_v<T>) {
        out = std::move(e);
    } else {
        try {
            out = std::move(e);
        } catch (...) {
            std::terminate();
        }
    }
}

// A T made at `raw` from v.
template <class T, class V>
[[gnu::always_inline]] inline void make_at(void* raw, V&& v) noexcept {
    if constexpr (std::is_nothrow_constructible_v<T, V&&>) {
        ::new (raw) T(std::forward<V>(v));
    } else {
        try {
            ::new (raw) T(std::forward<V>(v));
        } catch (...) {
            std::terminate();
        }
    }
}

}  // namespace wtc::rt

#endif
