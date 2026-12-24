// A class template's arguments are spelled one way in the class's record and
// another in its functions' symbols: 16UL and 16ul, const char * and char
// const*, 'a' and (char)97. The functions were taken for another class's,
// and none of these lifted.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: locked queue q_ in Named<int, 16UL> lifts
// CHECK-DAG: locked queue q_ in Of<const char *> lifts
// CHECK-DAG: locked queue q_ in Of<const Item *const *> lifts
// CHECK-DAG: locked queue q_ in Of<std::array<int, 3UL>> lifts
// CHECK-DAG: locked queue q_ in Of<std::function<int (const std::__cxx11::basic_string<{{.*}}> &)>> lifts
// CHECK-DAG: locked queue q_ in Tagged<'a'> lifts

#include <array>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <string>

template <class T, std::size_t N>
class Named {
    std::queue<T> q_;
    std::mutex m_;
    char name_[N];

public:
    void push(T v) { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};
template <class T>
class Of {
    std::queue<T> q_;
    std::mutex m_;

public:
    void push(T v) { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};
template <char C>
class Tagged {
    std::queue<int> q_;
    std::mutex m_;

public:
    void push(int v) { std::lock_guard<std::mutex> l(m_); q_.push(v); }
    bool try_pop(int& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop();
        return true;
    }
};
struct Item {};

template <class Q, class T>
void use(T v) {
    Q q;
    T out{};
    q.push(v);
    q.try_pop(out);
}

int main() {
    use<Named<int, 16>>(1);
    use<Of<const char*>>("a");
    use<Of<const Item* const*>>(static_cast<const Item* const*>(nullptr));
    use<Of<std::array<int, 3>>>(std::array<int, 3>{});
    use<Of<std::function<int(const std::string&)>>>(std::function<int(const std::string&)>());
    use<Tagged<'a'>>(1);
}
