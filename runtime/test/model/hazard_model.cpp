// Model-checking configurations of the hazard pointers (hazard.hpp), for
// GenMC's RC11 mode, run by run.sh in this directory: a writer replaces a
// shared node and retires the old one, with a scan at every retire, while
// readers protect the node they read. GenMC reports a read of a freed node.
//
//   hazard_one       one reader, protecting twice; the writer replaces the
//                    node twice
//   hazard_two       two readers, one replacement
//   hazard_mark      one reader that publishes the domain's mark
//                    (protect_all) and reads once; two replacements
//   hazard_handover  a thread takes a record, replaces the node, retires
//                    the old one and gives the record back, while another
//                    takes a record, perhaps that one with what is left in
//                    it, and reads
//
// Compiled with CONFIG set to one of the above (run.sh does).
#define WTC_MODEL_HAZARD 1
#include "genmc_env.hpp"

#define hazard_one 1
#define hazard_two 2
#define hazard_mark 3
#define hazard_handover 4

namespace hazard = wtc::rt::hazard;

struct item : hazard::node {
    int v = 7;
};
static std::atomic<item*> shared;

static void replace(hazard::record& r) {
    hazard::retire(r, shared.exchange(new item, std::memory_order_seq_cst));
}
#if CONFIG == hazard_mark
static int domain[2];
static std::atomic<std::uint64_t> retires{0};
#endif

#if CONFIG == hazard_handover
static void* writer(void*) {
    hazard::record* r = hazard::acquire();
    hazard::t_record = r;
    replace(*r);
    hazard::release(r);
    return nullptr;
}
static void* reader(void*) {
    hazard::record* r = hazard::acquire();
    hazard::t_record = r;
    item* p = hazard::protect(*r, 0, shared);
    assert(p->v == 7);
    hazard::release(r);
    return nullptr;
}
int main() {
    hazard::prepare();
    shared.store(new item);
    pthread_t w, r;
    pthread_create(&w, nullptr, writer, nullptr);
    pthread_create(&r, nullptr, reader, nullptr);
    pthread_join(w, nullptr);
    pthread_join(r, nullptr);
    return 0;
}
#else
#if CONFIG == hazard_one
enum { READERS = 1, READS = 2, WRITES = 2 };
#elif CONFIG == hazard_two
enum { READERS = 2, READS = 1, WRITES = 1 };
#elif CONFIG == hazard_mark
enum { READERS = 1, READS = 1, WRITES = 2 };
#else
#error "CONFIG: one of the configurations listed at the top"
#endif

static void* reader(void* a) {
    bind(static_cast<unsigned>(reinterpret_cast<uintptr_t>(a)));
    hazard::record& r = *hazard::t_record;
    for (int i = 0; i < READS; ++i) {
#if CONFIG == hazard_mark
        hazard::protect_all(r, 0, domain, retires.load(std::memory_order_seq_cst));
        item* p = shared.load(std::memory_order_seq_cst);
#else
        item* p = hazard::protect(r, 0, shared);
#endif
        assert(p->v == 7);
        hazard::clear(r, 0);
    }
    return nullptr;
}
static void* writer(void*) {
    bind(0);
    for (int i = 0; i < WRITES; ++i) {
#if CONFIG == hazard_mark
        item* old = shared.exchange(new item, std::memory_order_seq_cst);
        // Counted after the unlink and before the retire, as
        // segment_queue's retire_one does.
        const std::uint64_t n = retires.load(std::memory_order_relaxed) + 1;
        retires.store(n, std::memory_order_seq_cst);
        hazard::retire(*hazard::t_record, old, domain, n);
#else
        replace(*hazard::t_record);
#endif
    }
    return nullptr;
}
int main() {
    setup(READERS + 1);
    shared.store(new item, std::memory_order_relaxed);
    pthread_t w, r[READERS];
    pthread_create(&w, nullptr, writer, nullptr);
    for (int i = 0; i < READERS; ++i)
        pthread_create(&r[i], nullptr, reader, reinterpret_cast<void*>(uintptr_t(i + 1)));
    pthread_join(w, nullptr);
    for (int i = 0; i < READERS; ++i) pthread_join(r[i], nullptr);
    return 0;
}
#endif
