// What a path touches, and which other threads' code touches it too.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --wtc-path-report=root=Engine::tick -o /dev/null 2>&1 | FileCheck %s
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --wtc-path-report=root=Engine::twice -o /dev/null 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not wtc-opt %t.cir --wtc-path-report=root=Engine::none -o /dev/null 2>&1 | FileCheck %s --check-prefix=NONE
// RUN: not wtc-opt %t.cir --wtc-path-report=root=over -o /dev/null 2>&1 | FileCheck %s --check-prefix=MANY
// RUN: %wtc_cc --report-path Engine::tick -std=c++17 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=CC
//
// CHECK-DAG: path: the global ticks_seen written here: other threads' code reads it
// CHECK-DAG: path: Engine::book_ written here: no other thread's code names it
// CHECK-DAG: path: Engine::limit_ read here: other threads' code only reads it
// CHECK-DAG: path: Engine::total_ written here: of the others only main's thread names it
// CHECK-DAG: path: Engine::beat_ written here: other threads' code reads it
// CHECK-DAG: note: read by Engine::watch
// CHECK-DAG: path: Engine::paused_ read here: other threads' code writes it
// CHECK-DAG: note: written by Engine::watch
// CHECK-DAG: path: Engine::lent_ written here: its address is kept, and may be used where it is not named
// CHECK-DAG: path: Fast::seen_ written here: no other thread's code names it
// What a std::function calls is on the path too.
// CHECK-DAG: path: Ledger::sent_ written here: other threads' code reads it
// CHECK-DAG: note: read by Ledger::sent, reached from Engine::watch
// CHECK-DAG: path: from Engine::tick, {{[0-9]+}} functions: 5 fields no other thread's code names, 1 it only reads, 1 only main's thread names, 4 shared, 1 whose address is kept
// CHECK-DAG: note: runs on the thread of Engine::loop
// CHECK-DAG: note: copied as values, not followed by field: Order
// CHECK-NOT: Order::
// CHECK-NOT: unused
//
// TWO: path: Engine::both_ written here: other threads' code writes it
// TWO-DAG: runs on the thread of Engine::loop
// TWO-DAG: runs on the thread of Engine::watch
//
// NONE: error: wtc: path: no function here is named Engine::none
// MANY: error: wtc: path: several functions are named over; give the symbol
// CC: path: Engine::book_ written here: no other thread's code names it

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

std::atomic<long> ticks_seen{0};

struct Order { long price = 0; int volume = 0; };
struct Strategy { virtual ~Strategy() = default; virtual void on_tick(const Order& o) = 0; };
struct Fast : Strategy { long seen_ = 0; void on_tick(const Order& o) override { seen_ += o.price; } };

int over(int x) { return x; }
int over(long x) { return static_cast<int>(x); }

class Ledger {
    std::atomic<long> sent_{0};

public:
    void send(long n) { sent_ += n; }
    long sent() const { return sent_; }
};

class Engine {
    long book_ = 0, limit_, total_ = 0, lent_ = 0, both_ = 0;
    std::atomic<long> beat_{0};
    std::atomic<bool> paused_{false}, stop_{false};
    std::mutex m_;
    Order last_;
    Strategy* s_;
    std::function<long()> later_;
    std::function<void(long)> out_;
    const Ledger& ledger_;

public:
    Engine(long limit, Strategy* s, Ledger& to, std::function<void(long)> out)
        : limit_(limit), s_(s), out_(std::move(out)), ledger_(to) { long& l = lent_; later_ = [&l] { return l; }; }
    void twice() { std::lock_guard<std::mutex> l(m_); ++both_; }
    void tick(const Order& o) {
        if (paused_.load() || o.price > limit_) return;
        book_ = o.price;
        lent_ = o.price;
        ++total_;
        ++ticks_seen;
        beat_.store(o.price);
        last_ = o;
        s_->on_tick(o);
        out_(o.price);
    }
    void loop() { for (long i = 0; i < 100; ++i) { Order o; o.price = i; tick(o); } twice(); }
    long watch() {
        twice();
        if (beat_.load() > limit_) paused_.store(true);
        return ticks_seen.load() + ledger_.sent();
    }
    long unused_reader() { return book_; }  // nothing calls it
    long total() const { return total_; }
};

int main() {
    Fast f;
    Ledger ledger;
    Engine e(50, &f, ledger, [&ledger](long n) { ledger.send(n); });
    std::thread a(&Engine::loop, &e), b(&Engine::watch, &e);
    a.join();
    b.join();
    return e.total() + over(1) + over(2L) > 0 ? 0 : 1;
}
