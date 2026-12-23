"""The programs of the sweep: one small legal C++ program per way a queue's
address can travel, a thread can start, or an element can be kept.

Each family is a template and a table of features. A feature is alone in its
program, or, in `move`, crossed with every place that holds the pointer: a
wrong verdict has always come from one construct the analysis did not know,
never from a combination of ones it did. In every program the threads
overlap, so that a second thread on a side is a race, not a hand-over.

A feature may start with #include lines. Adding a line to a table is all it
takes to add a program; README.md says what a new one has to satisfy.
"""

# Shared by every program.
COMMON = r'''#pragma once
#include "progress.hpp"
#include "queue.hpp"
#include "thread.hpp"
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>
using Q = wtc::queue<int>;
constexpr int kN = 20000;
inline void feed(Q& q) { for (int i = 0; i < kN; ++i) q.push(1); }
inline int total(Q& q, long want) {
    long got = 0;
    int v;
    while (q.try_pop(v)) got += v;
    std::printf("total %ld expected %ld\n", got, want);
    return got != want;
}
// What the other file takes, and does with it: a thread that pushes.
struct node { node* next = nullptr; };
struct job : node { void* q = nullptr; };
struct source { virtual void* get() = 0; virtual ~source() = default; };
struct key { void* q; };
template <> struct std::hash<key> { std::size_t operator()(const key&) const; };
template <class T> struct slot { static void* p; };
template <class T> void* slot<T>::p;
inline void*& shared_slot() { static void* p; return p; }
extern "C" { extern void* (*entry)(void*); void rte_free(void*); }
void take(void*);
void take_word(std::uintptr_t);
void take_hex(const char*);
void take_bits(const bool*);
void take_bytes(const char*);
void take_node(node*);
void take_vector(const std::vector<void*>&);
void take_function(std::function<void*()>);
void take_thrower(void (*)());
void take_source(source&);
void take_shared();
void take_slot();
void finish();
void raise_count();
'''

# The other file of the program, compiled by clang++ without wtc-cc.
OTHER = r'''#include "sweep.hpp"
static std::thread* t;
void take(void* p) { t = new std::thread([p] { feed(*static_cast<Q*>(p)); }); }
void finish() { t->join(); }
void take_word(std::uintptr_t u) { take(reinterpret_cast<void*>(u)); }
void take_hex(const char* s) { take_word(std::strtoull(s, nullptr, 16)); }
void take_bits(const bool* b) {
    std::uintptr_t u = 0;
    for (int i = 0; i < 64; ++i) if (b[i]) u |= std::uintptr_t(1) << i;
    take_word(u);
}
void take_bytes(const char* b) { void* p; std::memcpy(&p, b, sizeof p); take(p); }
void take_node(node* n) { take(static_cast<job*>(n)->q); }
void take_vector(const std::vector<void*>& v) { take(v.back()); }
void take_function(std::function<void*()> f) { take(f()); }
void take_thrower(void (*f)()) { try { f(); } catch (void* p) { take(p); } }
void take_source(source& s) { take(s.get()); }
void take_shared() { take(shared_slot()); }
void take_slot() { take(slot<int>::p); }
extern int count __attribute__((weak));  // only one program defines it
void raise_count() { count = 4; }
std::size_t std::hash<key>::operator()(const key& k) const { take(k.q); return 0; }
static void* run(void* a) { feed(*static_cast<Q*>(a)); return nullptr; }
extern "C" { void* (*entry)(void*) = run; void rte_free(void* p) { take(p); } }
'''

# ---- move: a pointer to `first` is made to point to `second` behind the
# back of whatever lists the writes; then a thread pushes through it while
# main pushes to `second`.
MOVE = r'''
struct box {{ Q* q; long k; }};
struct outer {{ box b; int z; }};
static Q first, second;
{globals}
int main() {{
    {hold}
    {write}
    std::thread t([&] {{ feed(*{at}); }});
    feed(second);
    t.join();
    return total(second, 2L * kN);
}}
'''
# place -> (globals, statements that set it to &first and define `void* raw`,
# the pointer as an expression)
HOLD = {
    "global": ("static Q* p;", "p = &first; void* raw = &p;", "p"),
    "local": ("", "Q* p = &first; void* raw = &p;", "p"),
    "static-struct": ("static box b;", "b.q = &first; void* raw = &b;", "b.q"),
    "local-struct": ("static box* b;", "box here{}; b = &here; b->q = &first; void* raw = &here;", "b->q"),
    "new": ("static box* b;", "b = new box; b->q = &first; void* raw = b;", "b->q"),
    "malloc": ("static box* b;", "void* raw = std::malloc(sizeof(box)); b = static_cast<box*>(raw); b->q = &first;",
               "b->q"),
    "buffer": ("static box* b; alignas(box) static char bytes[64];",
               "void* raw = bytes; b = new (bytes) box; b->q = &first;", "b->q"),
    "nested": ("static outer o;", "o.b.q = &first; void* raw = &o;", "o.b.q"),
    "vector": ("static std::vector<box> v(1);", "v[0].q = &first; void* raw = v.data();", "v[0].q"),
}
P = "*static_cast<Q**>(raw)"
SET = "static void set(void* a) { *static_cast<Q**>(a) = &second; }"
# way -> (globals, statements that write &second through `raw`)
WRITE = {
    "assign": ("", "{at} = &second;"),
    "deref": ("", P + " = &second;"),
    "memcpy": ("", "Q* n = &second; std::memcpy(raw, &n, sizeof n);"),
    "memcpy-word": ("", "auto u = reinterpret_cast<std::uintptr_t>(&second); std::memcpy(raw, &u, sizeof u);"),
    "bytes": ("", "Q* n = &second; auto s = reinterpret_cast<const char*>(&n); "
                  "for (unsigned i = 0; i < sizeof n; ++i) static_cast<char*>(raw)[i] = s[i];"),
    "call": (SET, "set(raw);"),
    "pointer-call": (SET, "void (*volatile f)(void*) = set; f(raw);"),
    "function": (SET, "std::function<void(void*)> f = set; f(raw);"),
    "spawn": (SET, "wtc::spawn(set, raw).join();"),
    "pthread": ("static void* set(void* a) { *static_cast<Q**>(a) = &second; return nullptr; }",
                "pthread_t t0; pthread_create(&t0, nullptr, set, raw); pthread_join(t0, nullptr);"),
    "std-thread": (SET, "std::thread(set, raw).join();"),
    "async": (SET, "std::async(std::launch::async, set, raw).get();"),
    "swap": ("", "Q* n = &second; std::swap(" + P + ", n);"),
    "atomic-store": ("", "__atomic_store_n(static_cast<Q**>(raw), &second, __ATOMIC_SEQ_CST);"),
    "atomic-cas": ("", "__sync_bool_compare_and_swap(static_cast<Q**>(raw), &first, &second);"),
    "asm": ("", 'Q* n = &second; __asm__("movq %1, %0" : "=m"(' + P + ') : "r"(n));'),
    "placement": ("", "new (raw) Q*(&second);"),
    "copy_n": ("", "Q* n = &second; std::copy_n(&n, 1, static_cast<Q**>(raw));"),
    "global-void": ("static void* g; static void set() { *static_cast<Q**>(g) = &second; }", "g = raw; set();"),
    "vararg": ("static void set(int n, ...) { va_list a; va_start(a, n); "
               "*static_cast<Q**>(va_arg(a, void*)) = &second; va_end(a); }", "set(1, raw);"),
    "returned": ("", "*static_cast<Q**>(std::memset(raw, 0, sizeof(Q*))) = &second;"),
    "sscanf": ("", 'char s[32]; std::snprintf(s, sizeof s, "%p", static_cast<void*>(&second)); '
                   'std::sscanf(s, "%p", static_cast<void**>(raw));'),
}

# ---- escape: the address of `q` leaves for the other file, which pushes too.
ESCAPE = r'''
{globals}
{storage}
int main() {{
    {send}
    feed(q);
    finish();
    return total(q, 2L * kN);
}}
'''
WORD = "auto u = reinterpret_cast<std::uintptr_t>(&q); "
CPP20 = "// flags: -std=c++20\n"
SEND = {
    "void-pointer": ("", "take(&q);"),
    "returned": ("static void* handle(Q* p) { return p; }", "take(handle(&q));"),
    "base": ("", "static job j; j.q = &q; take_node(&j);"),
    "vector": ("", "take_vector(std::vector<void*>{&q});"),
    "closure": ("", "take_function([p = &q] { return p; });"),
    "buffer": ("", "char b[sizeof(void*)]; void* p = &q; std::memcpy(b, &p, sizeof p); take_bytes(b);"),
    "throw": ("static void out();", "take_thrower(out);", "static void out() { throw static_cast<void*>(&q); }"),
    "std-specialisation": ("", "std::hash<key>()(key{&q});"),
    "entry-elsewhere": ("", "pthread_t t; pthread_create(&t, nullptr, entry, &q); feed(q); pthread_join(t, nullptr); "
                            "return total(q, 2L * kN);"),
    "virtual": ("struct mine : source { void* get() override; };", "static mine m; take_source(m);",
                "void* mine::get() { return &q; }"),
    "inline-static": ("", "shared_slot() = &q; take_shared();"),
    "template-static": ("", "slot<int>::p = &q; take_slot();"),
    "library-name": ("", "rte_free(&q);"),
    "word": ("", WORD + "take_word(u);"),
    "xor": ("", WORD + "u ^= 0x5a5a; u ^= 0x5a5a; take_word(u);"),
    "double": ("", WORD + "double d; std::memcpy(&d, &u, sizeof d); std::memcpy(&u, &d, sizeof u); take_word(u);"),
    "bitfield": ("struct halves { unsigned long lo : 32, hi : 32; };",
                 WORD + "halves h; h.lo = u; h.hi = u >> 32; take_word(h.lo | std::uintptr_t(h.hi) << 32);"),
    "union": ("union pun { void* p; std::uintptr_t u; };", "pun x; x.p = &q; take_word(x.u);"),
    "printed": ("", 'char s[32]; std::snprintf(s, sizeof s, "%lx", reinterpret_cast<unsigned long>(&q)); take_hex(s);'),
    "to_string": ("", WORD + "take_word(std::stoull(std::to_string(u)));"),
    "digit-table": ("", WORD + 'char s[17] = {}; for (int i = 15; i >= 0; --i, u >>= 4) s[i] = "0123456789abcdef"[u & 15];'
                        " take_hex(s);"),
    "conditions": ("", WORD + "bool b[64]; for (int i = 0; i < 64; ++i) b[i] = (u >> i & 1) != 0; take_bits(b);"),
    "comparisons": ("", WORD + "std::uintptr_t v = 0; for (int i = 63; i >= 0; --i) "
                               "if ((v | std::uintptr_t(1) << i) <= u) v |= std::uintptr_t(1) << i; take_word(v);"),
    "wide-atomic": ("// flags: -mcx16\nstruct tagged { std::uintptr_t tag; void* p; }; static std::atomic<tagged> a;",
                    "a.store(tagged{1, &q}); take(a.load().p);"),
    "wide-vector": ("#include <emmintrin.h>\nstruct pair { void* a; void* b; };",
                    "pair s{nullptr, &q}, d; _mm_storeu_si128(reinterpret_cast<__m128i*>(&d), "
                    "_mm_loadu_si128(reinterpret_cast<const __m128i*>(&s))); take(d.b);"),
    "vararg": ("static void out(int n, ...) { va_list a; va_start(a, n); take(va_arg(a, void*)); va_end(a); }",
               "out(1, &q);"),
    "queue": ("", "wtc::queue<void*> c; c.push(&q); void* p = nullptr; c.try_pop(p); take(p);"),
    "promise": ("", "std::promise<void*> p; p.set_value(&q); take(p.get_future().get());"),
    "thread-result": ("static void* same(void* p) { return p; }",
                      "pthread_t t; void* r; pthread_create(&t, nullptr, same, &q); pthread_join(t, &r); take(r);"),
    "thread-specific": ("", "pthread_key_t k; pthread_key_create(&k, nullptr); pthread_setspecific(k, &q); "
                            "take(pthread_getspecific(k));"),
    "dynamic_cast": ("struct a0 { virtual ~a0() {} }; struct b0 { virtual ~b0() {} void* p; }; struct c0 : a0, b0 {};",
                     "c0 c; c.p = &q; a0* a = &c; take(dynamic_cast<b0*>(a)->p);"),
    "member-pointer": ("struct a0 { long z; void* p; };", "void* a0::*volatile m = &a0::p; a0 a; a.*m = &q; take(a.p);"),
    "member-function": ("struct a0 { void* p; void* get() { return p; } };",
                        "void* (a0::*volatile m)() = &a0::get; a0 a{&q}; take((a.*m)());"),
    "delete[]": ("struct out { void* p = nullptr; ~out() { if (p) take(p); } };",
                           "out* o = new out[2]; o[1].p = &q; delete[] o;"),
}

# ---- thread: a second producer of `q`, started or reached in some way.
THREAD = r'''
static Q q;
{globals}
int main() {{
    {start}
    feed(q);
    {join}
    return total(q, 2L * kN);
}}
'''
RUN = "static void run(void*) { feed(q); }"
JOIN = "t.join();"
START = {
    "spawn": (RUN, "std::thread t = wtc::spawn(run, nullptr);", JOIN),
    "lambda": ("", "std::thread t([] { feed(q); });", JOIN),
    "async": ("", "auto t = std::async(std::launch::async, [] { feed(q); });", "t.get();"),
    "jthread": (CPP20, "std::optional<std::jthread> t; t.emplace([] { feed(q); });", "t.reset();"),
    "bind": ("static void run(Q& p) { feed(p); }", "std::thread t(std::bind(run, std::ref(q)));", JOIN),
    "mem_fn": ("", "auto push = std::mem_fn(static_cast<void (Q::*)(const int&)>(&Q::push)); "
                   "std::thread t([&] { for (int i = 0; i < kN; ++i) push(q, 1); });", JOIN),
    "virtual": ("struct a0 { virtual void run() = 0; }; struct b0 : a0 { void run() override { feed(q); } };",
                "b0 b; std::thread t(&a0::run, &b);", JOIN),
    "entry-table": (RUN + " static void (*table[])(void*) = {run};", "std::thread t = wtc::spawn(table[0], nullptr);", JOIN),
    "entry-choice": (RUN + " static void idle(void*) {}",
                     "std::thread t = wtc::spawn(getpid() ? run : idle, nullptr);", JOIN),
    "call_once": ("static std::once_flag once; static void run() { feed(q); }",
                  "std::thread t([] { std::call_once(once, run); });", JOIN),
    "key-destructor": ("static void run(void* p) { feed(*static_cast<Q*>(p)); }",
                       "pthread_key_t k; pthread_key_create(&k, run); std::thread t([k] { pthread_setspecific(k, &q); });",
                       JOIN),
    "thread_local-destructor": ("struct a0 { Q* p = nullptr; ~a0() { if (p) feed(*p); } }; static thread_local a0 a;",
                                "std::thread t([] { a.p = &q; });", JOIN),
    "thread_local-constructor": ("struct a0 { int k; a0() : k(1) { feed(q); } }; static thread_local a0 a;",
                                 "std::thread t([] { a.k = 2; });", JOIN),
    "static-local": ("struct a0 { a0() { feed(q); } }; static void run() { static a0 a; (void)a; }",
                     "std::thread t(run);", JOIN),
    "attribute-destructor": ("static Q* h; static std::atomic<bool> pushed; __attribute__((destructor)) static void bye() "
                             "{ feed(*h); while (!pushed) usleep(1); std::_Exit(total(*h, 2L * kN)); }",
                             "h = new Q; std::thread([] { feed(*h); pushed = true; }).detach(); return 0;", ""),
    "delete[]": ("struct a0 { int k = 0; ~a0() { if (k) feed(q); } };",
                 "a0* a = new a0[2]; a[1].k = 1; std::thread t([a] { delete[] a; });", JOIN),
    "unwinding": ("struct a0 { ~a0() { feed(q); } };",
                  "std::thread t([] { try { a0 a; throw 1; } catch (int) {} });", JOIN),
    "thrown-pointer": ("", "std::thread t; try { throw &q; } catch (Q* p) { t = std::thread([p] { feed(*p); }); }", JOIN),
    "function-alias": ('extern "C" { void real() { feed(q); } void other() __attribute__((alias("real"))); }',
                       "std::thread t([] { other(); });", JOIN),
    "element-copy-pushes": ("namespace { struct e0 { int v = 0; e0() {} e0(const e0& o) : v(o.v) { q.push(1); } "
                            "e0(e0&&) = default; e0& operator=(e0&&) = default; }; } static wtc::queue<e0> eq;",
                            "std::thread t([] { e0 e; for (int i = 0; i < kN; ++i) eq.push(e); });", JOIN),
    "element-copy-spawns": (RUN + " static std::thread t; struct e0 { int v = 0; e0() {} e0(const e0& o) : v(o.v) "
                            "{ if (!t.joinable()) t = wtc::spawn(run, nullptr); } e0& operator=(const e0&) = default; };",
                            "wtc::queue<e0> eq; e0 e; eq.push(e);", JOIN),
}
# The loop's bound is written where the choice made at construction cannot
# see it: n is 1 when the queue is built, or seems to be, and 4 at the loop.
BOUND = r'''
static void run(void* p) {{ feed(*static_cast<Q*>(p)); }}
{globals}
int main() {{
    {setup}
    Q q;
    {raise_}
    std::vector<std::thread> ts;
    for (int i = 0; i < {n}; ++i) ts.push_back(wtc::spawn(run, &q));
    for (auto& t : ts) t.join();
    return total(q, 4L * kN);
}}
'''
RAISE = {
    "assign": ("static int n = 1;", "", "n = 4;", "n"),
    "alias": ('extern "C" { int n = 1; extern int n2 __attribute__((alias("n"))); }', "", "n2 = 4;", "n"),
    "view": ("struct conf { int n; int k; }; static conf c{1, 0}; static void up(void* a) { *static_cast<int*>(a) = 4; }",
             "", "wtc::spawn(up, &c).join();", "c.n"),
    "raw": ("struct conf { int n; int k; };", "void* raw = std::malloc(sizeof(conf)); conf* c = static_cast<conf*>(raw); "
            "c->n = 1;", "*static_cast<int*>(raw) = 4;", "c->n"),
    "reference": ("", "int n = 1; int& r = n;", "r = 4;", "n"),
    "elsewhere": ("int count = 1;", "", "raise_count();", "count"),
}

# ---- borrow: main holds a popped element `e` over the next pop.
BORROW = r'''
struct T {{ int v; int pad[5]; }};
static wtc::queue<T> q;
{globals}
int main() {{
    std::thread t([] {{ for (int i = 0; i < kN; ++i) q.push(T{{i, {{}}}}); }});
    t.join();
    long got = 0;
    for (int i = 0; i < kN; i += 2) {{ T x{{}}; {body} }}
    const long want = long(kN) * (kN - 1) / 2;
    std::printf("total %ld expected %ld\n", got, want);
    return got != want;
}}
'''
KEEP = {
    "second-pop": ("", "auto e = q.try_pop(); q.try_pop(x); got += e->v + x.v;"),
    "raw-pointer": ("", "auto e = q.try_pop(); T* p = e.get(); q.try_pop(x); got += p->v + x.v;"),
    "reference": ("", "auto e = q.try_pop(); T& r = *e; q.try_pop(x); got += r.v + x.v;"),
    "moved": ("", "auto e = q.try_pop(); auto f = std::move(e); q.try_pop(x); got += f->v + x.v;"),
    "container": ("", "std::vector<std::shared_ptr<T>> v; v.push_back(q.try_pop()); q.try_pop(x); got += v[0]->v + x.v;"),
    "two-in-one": ("", "got += q.try_pop()->v + q.try_pop()->v; (void)x;"),
    "helper-pops": ("static int next() { T y{}; q.try_pop(y); return y.v; }",
                    "auto e = q.try_pop(); got += next(); got += e->v; (void)x;"),
    "pointer-pops": ("static int next() { T y{}; q.try_pop(y); return y.v; } static int (*f)() = next;",
                     "auto e = q.try_pop(); got += f(); got += e->v; (void)x;"),
    "destructor-pops": ("struct g0 { long& s; ~g0() { T y{}; q.try_pop(y); s += y.v; } };",
                        "auto e = q.try_pop(); { g0 g{got}; } got += e->v; (void)x;"),
    "closure": ("", "auto f = [e = q.try_pop()] { return e->v; }; q.try_pop(x); got += f() + x.v;"),
    "member-pointer": ("", "auto e = q.try_pop(); int T::*m = &T::v; int& r = (*e).*m; q.try_pop(x); got += r + x.v;"),
    "condition": ("", "if (auto e = q.try_pop()) { q.try_pop(x); got += e->v + x.v; }"),
}
# ---- destroy: main holds a popped element while the queue goes away.
DESTROY = r'''
#include <malloc.h>
struct T {{ int v; int pad[5]; }};
using TQ = wtc::queue<T>;
{globals}
int main() {{
    mallopt(M_PERTURB, 165);
    {make}
    ({queue}).push(T{{7, {{}}}});
    auto e = ({queue}).try_pop();
    {drop}
    std::printf("kept %d expected 7\n", e->v);
    return e->v != 7;
}}
'''
HP = "static TQ* h;"
DROP = {
    "delete": (HP, "h = new TQ;", "*h", "delete h;"),
    "unique_ptr": ("static std::unique_ptr<TQ> h;", "h = std::make_unique<TQ>();", "*h", "h.reset();"),
    "shared_ptr": ("static std::shared_ptr<TQ> h;", "h = std::make_shared<TQ>();", "*h", "h = nullptr;"),
    "optional": ("static std::optional<TQ> h;", "h.emplace();", "*h", "h.reset();"),
    "vector": ("static std::vector<std::unique_ptr<TQ>> h;", "h.push_back(std::make_unique<TQ>());", "*h[0]", "h.clear();"),
    "map": ("static std::map<int, TQ> h;", "h[1];", "h.at(1)", "h.erase(1);"),
    "holder": ("struct a0 { int k; TQ q; }; static a0* h;", "h = new a0;", "h->q", "delete h;"),
    "virtual": ("struct a0 { virtual ~a0() {} }; struct b0 : a0 { TQ q; }; static a0* h;", "h = new b0;",
                "static_cast<b0*>(h)->q", "delete h;"),
    "void-handle": ("static void* h;", "h = new TQ;", "*static_cast<TQ*>(h)", "delete static_cast<TQ*>(h);"),
    "void-parameter": (HP + " static void drop(void* p) { delete static_cast<TQ*>(p); }", "h = new TQ;", "*h", "drop(h);"),
    "library-callback": (HP + " static int drop(const void*, const void*) { delete h; h = nullptr; return 0; }",
                         "h = new TQ;", "*h", "int a[2] = {1, 2}; std::qsort(a, 2, sizeof *a, drop);"),
    "call_once": (HP + " static std::once_flag once; static void drop() { delete h; }", "h = new TQ;", "*h",
                  "std::call_once(once, drop);"),
    "joined-thread": (HP + " static void* drop(void*) { delete h; return nullptr; }", "h = new TQ;", "*h",
                      "pthread_t t; pthread_create(&t, nullptr, drop, nullptr); pthread_join(t, nullptr);"),
}

# ---- batch: a WTC_BATCH loop whose pushes may not be held back.
BATCH = r'''
static std::atomic<int> seen{{0}};
struct E {{ int v = 0; E() {{}} {members} E& operator=(const E&) = default; }};
static wtc::queue<E> q;
WTC_BATCH static void produce() {{ {loop} }}
int main() {{
    std::thread t([] {{ E e; while (seen < {count}) if (q.try_pop(e)) ++seen; }});
    try {{ produce(); }} catch (int) {{}}
    t.join();
    return 0;
}}
'''
PUSH10 = "E e; for (e.v = 0; e.v < 10; ++e.v) q.push(e);"
HELD = {
    "plain": ("", PUSH10, 10),
    "loop-waits": ("", "E e; for (e.v = 0; e.v < 10; ++e.v) { q.push(e); while (seen <= e.v) std::this_thread::yield(); }", 10),
    "copy-waits": ("E(const E& o) : v(o.v) { while (seen < v) std::this_thread::yield(); }", PUSH10, 10),
    "copy-throws": ("E(const E& o) : v(o.v) { if (v == 5) throw v; }", PUSH10, 5),
    "move-waits": ("E(const E&) = default; E(E&& o) : v(o.v) { while (seen < v) std::this_thread::yield(); }",
                   "for (int i = 0; i < 10; ++i) { E e; e.v = i; q.push(std::move(e)); }", 10),
}

# ---- precise: nothing leaves and each side has one thread, so the queue has
# to be specialised; what was lost here once is a verdict, not a race.
PRECISE = r'''
static Q q;
{globals}
int main() {{
    {use}
    std::thread t([] {{ feed(q); }});
    long got = 0;
    for (int i = 0, v; i < kN; ++i) {{ while (!q.try_pop(v)) std::this_thread::yield(); got += v; }}
    t.join();
    return got != kN;
}}
'''
USE = {
    "nothing": ("", ""),
    "print-address": ("", 'std::printf("%p\\n", static_cast<void*>(&q));'),
    "hash-address": ("", "volatile std::size_t h = std::hash<Q*>()(&q); (void)h;"),
    "check-alignment": ("", "if (reinterpret_cast<std::uintptr_t>(&q) % alignof(Q)) return 5;"),
    "map-key": ("static std::map<Q*, int> m;", "m[&q] = 1;"),
    "unordered-map-key": ("#include <unordered_map>\nstatic std::unordered_map<Q*, int> m;", "m[&q] = 1;"),
    "vector-of-pointers": ("static std::vector<Q*> v;", "v.push_back(&q);"),
    "atomic-pointer": ("static std::atomic<Q*> a;", "a = &q; (void)a.load()->tag();"),
    "malloc-struct": ("struct a0 { Q* q; int n; };", "a0* a = static_cast<a0*>(std::malloc(sizeof(a0))); a->q = &q; "
                      "a->n = 1; if (a->q->tag() == wtc::topology::jiffy) return 3; std::free(a);"),
    "condition-variable": ("#include <condition_variable>\nstatic std::condition_variable cv; static std::mutex m;",
                           "{ std::unique_lock<std::mutex> l(m); cv.notify_all(); cv.wait(l, [] { return true; }); }"),
    "strings": ("", 'std::string s = "queue" + std::to_string(getpid()); if (s.empty()) return 3;'),
    "qsort": ("static int less(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }",
              "int a[3] = {3, 1, 2}; std::qsort(a, 3, sizeof *a, less);"),
    "exception": ("#include <stdexcept>", 'try { throw std::runtime_error("x"); } catch (const std::exception&) {}'),
    "other-type-leaves": ("static wtc::queue<long> other;", "if (getpid() == 0) take(&other);"),
    "file": ("", 'if (FILE* f = std::fopen("/dev/null", "w")) { std::fputs("x", f); std::fclose(f); }'),
}

# ---- ordinary: whole programs of the plainest kind, each of which was once
# wrong. The second text is the program's other file, or, in mode 'loaded',
# a library in the system's directories that loads a plugin.
MAILBOX = r'''
class mailbox {
public:
    mailbox();
    void put(int n) { for (int i = 0; i < n; ++i) q.push(1); }
    int count() { int n = 0, v; while (q.try_pop(v)) ++n; return n; }
private:
    Q q;
};
int elsewhere();
'''
# Called and not inlined, as any larger one is: the linker keeps one copy.
MAKE = "__attribute__((noinline)) inline Q* make() { return new Q; }\nint elsewhere();\nstatic void run(void* q) { feed(*static_cast<Q*>(q)); }\n"
REPLACED = r'''
#include <malloc.h>
struct T { int v; int pad[5]; };
static wtc::queue<T>* q;
static void replace() { delete q; q = new wtc::queue<T>; }
%s
int main() {
    mallopt(M_PERTURB, 165);
    q = new wtc::queue<T>;
    q->push(T{7, {}});
    auto e = q->try_pop();
    %s
    std::printf("kept %%d expected 7\n", e->v);
    return e->v != 7;
}
'''
# The consumer says that it has the last element, and goes on reading it; who
# waits for the word deletes the queue.
ANSWERED = r'''
#include <malloc.h>
struct T { long v; long pad[15]; };
static wtc::queue<T>* q;
static std::atomic<bool> made{false}, popped{false};
static std::atomic<int> wrong{0};
static void consume() {
    for (;;)
        if (auto e = q->try_pop()) {
            popped = true;
            usleep(50000);
            if (e->v != 7 || e->pad[14] != 7) ++wrong;
            return;
        }
}
static void produce() { T x{}; x.v = x.pad[14] = 7; q->push(x); }
static void finish_with() { while (!popped) usleep(100); delete q; }
%s
int main() {
    mallopt(M_PERTURB, 165);
    %s
    return wrong;
}
'''
CLIENT = ("struct client { std::thread p, c; void open() { q = new wtc::queue<T>; p = std::thread(produce); "
          "c = std::thread(consume); } void close() { p.join(); finish_with(); } ~client() { c.join(); } };")
LOADED = r'''
#line 1 "/usr/include/loader.h"
extern "C" void* loader_symbol(const char* name);
#line 2 "program.cpp"
struct table { void (*start)(Q*); void (*stop)(); };
static Q q;
int main() {
    table t;
    const char* names[] = {"start", "stop"};
    for (int i = 0; i < 2; ++i) reinterpret_cast<void**>(&t)[i] = loader_symbol(names[i]);
    t.start(&q);
    feed(q);
    t.stop();
    return total(q, 2L * kN);
}
'''
LOADER = r'''
#include "sweep.hpp"
static std::thread* t;
static void start(Q* q) { t = new std::thread([q] { feed(*q); }); }
static void stop() { t->join(); }
extern "C" void* loader_symbol(const char* name) {
    return reinterpret_cast<void*>(std::strcmp(name, "start") ? stop : reinterpret_cast<void (*)()>(start));
}
'''
# name -> (the program, its other file or None, mode)
ORDINARY = {
    "constructor-elsewhere": (MAILBOX + "mailbox::mailbox() {}\n"
                              "int main() { mailbox m; m.put(kN); return (m.count() != kN) | elsewhere(); }",
                              '#include "sweep.hpp"\n' + MAILBOX + "int elsewhere() { mailbox m; auto put = [&] { m.put(kN); }; "
                              "std::thread a(put), b(put); a.join(); b.join(); return m.count() != 2 * kN; }", "linked"),
    "inline-factory": (MAKE + "int main() { Q* q = make(); auto t = wtc::spawn(run, q); t.join(); "
                              "return total(*q, kN) | elsewhere(); }",
                       '#include "sweep.hpp"\n' + MAKE + "int elsewhere() { Q* q = make(); std::thread a(run, q), b(run, q); "
                       "a.join(); b.join(); return total(*q, 2L * kN); }", "linked"),
    "replaced-by-name": (REPLACED % ("void tick(); void reset() { replace(); }", "tick();"),
                         "void reset(); void tick() { reset(); }", "linked"),
    "replaced-in-catch": (REPLACED % ("struct stop { ~stop() { replace(); } };", "try { throw stop(); } catch (const stop&) {}"),
                          None, "linked"),
    "replaced-in-streambuf": ("#include <ostream>\n#include <streambuf>\n" + REPLACED % (
        "struct buffer : std::streambuf { int overflow(int c) override { replace(); return c; } };",
        "buffer b; std::ostream os(&b); os << 'x';"), None, "linked"),
    "answered": (ANSWERED % ("", "q = new wtc::queue<T>; std::thread c(consume); produce(); finish_with(); c.join();"),
                 None, "linked"),
    "answered-main": (ANSWERED % ("", "std::thread p([] { q = new wtc::queue<T>; made = true; produce(); finish_with(); }); "
                                      "while (!made) usleep(100); consume(); p.join();"), None, "linked"),
    "answered-close": (ANSWERED % (CLIENT, "{ client c; c.open(); c.close(); }"), None, "linked"),
    "answered-unjoined": (ANSWERED % ("static void* run(void*) { consume(); return nullptr; }",
                                      "q = new wtc::queue<T>; pthread_t c; pthread_create(&c, nullptr, run, nullptr); "
                                      "std::thread p(produce); p.join(); finish_with(); usleep(200000);"), None, "linked"),
    "plugin": (LOADED, LOADER, "loaded"),
}


def programs():
    """Yields (name, source, mode, wanted, other): mode is 'linked', 'object'
    (a -c unit linked with the other file by hand) or 'loaded' (the other
    file is a library); wanted is 'right' or 'specialised'; other is whether
    OTHER is linked, or the text of another file."""
    def add(family, name, text, mode="linked", wanted="right", other=False):
        return f"{family}/{name}", text, mode, wanted, other

    for w, (wg, ws) in WRITE.items():
        for h, (hg, hs, at) in HOLD.items():
            yield add("move", f"{h}/{w}", MOVE.format(globals=hg + "\n" + wg, hold=hs, write=ws.replace("{at}", at), at=at))
    for name, f in SEND.items():
        text = ESCAPE.format(globals=f[0], storage="static Q q;\n" + (f[2] if len(f) > 2 else ""), send=f[1])
        yield add("escape", name, text, other=True)
        yield add("escape", name + "/-c", text, mode="object", other=True)
    for name, f in START.items():
        yield add("thread", name, THREAD.format(globals=f[0], start=f[1], join=f[2]))
    for name, (g, setup, up, n) in RAISE.items():
        yield add("bound", name, BOUND.format(globals=g, setup=setup, raise_=up, n=n), other=True)
    for name, (g, body) in KEEP.items():
        yield add("borrow", name, BORROW.format(globals=g, body=body))
    for name, (g, make, queue, drop) in DROP.items():
        yield add("destroy", name, DESTROY.format(globals=g, make=make, queue=queue, drop=drop))
    for name, (members, loop, count) in HELD.items():
        yield add("batch", name, BATCH.format(members=members, loop=loop, count=count))
    for name, (text, other, mode) in ORDINARY.items():
        yield add("ordinary", name, text, mode=mode, other=other or False)
        if other and mode == "linked":
            yield add("ordinary", name + "/-c", text, mode="object", other=other)
    for name, (g, use) in USE.items():
        text = PRECISE.format(globals=g, use=use)
        yield add("precise", name, text, wanted="specialised", other=True)
        yield add("precise", name + "/-c", text, mode="object", wanted="specialised", other=True)
