// A pipe as a semaphore: one byte is read for each element, before it is taken,
// and written after it was pushed. Having taken one the consumer reads again,
// for a byte that comes only after the push it runs in. And the same by
// getline(), which glibc's headers call __getdelim() when they are optimised.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -DLINES -std=c++17 -O2 %s -o %t.lines.exe
// RUN: timeout 60 %t.lines.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1999000

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstdlib>
#include <unistd.h>
Ring<int, 4096> q;
int main() {
    int bell[2];
    if (pipe(bell)) return 1;
    long s = 0;
    std::thread consumer([&] {
#ifdef LINES
        FILE *f = fdopen(bell[0], "r");
        char *line = nullptr;
        size_t size = 0;
        for (int n = 0; n < 2000;) {
            int v;
            if (q.pop(v)) s += v, ++n;
            else if (q.empty() && getline(&line, &size, f) < 0) break;
        }
        free(line);
#else
        for (int n = 0; n < 2000;) {
            char c;
            int v;
            if (read(bell[0], &c, 1) != 1) break;
            if (q.pop(v)) s += v, ++n;
        }
#endif
    });
    for (int i = 0; i < 2000; ++i) {
        while (!q.push(i));
        if (write(bell[1], "\n", 1) != 1) return 1;
        if (i % 20 == 0) usleep(100);
    }
    consumer.join();
    printf("%ld\n", s);
}
