// The lock of a stream, which printing takes unseen.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: the program takes a stream's lock, which printing takes too

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <string.h>
Ring<int, 4096> q;
std::atomic<bool> up{false};
static char buf[1 << 20];
void eat() {
    for (int i = 0; i < 3001; ++i) {
        int v;
        while (!q.pop(v));
        if (!i)
            up = true;
        printf("x");
    }
}
int main() {
    setvbuf(stdout, buf, _IOFBF, sizeof buf);
    std::thread a(eat);
    q.push(0);
    while (!up);
    for (int i = 0; i < 3000; ++i) {
        flockfile(stdout);
        printf("(");
        q.push(i);
        printf(")");
        funlockfile(stdout);
    }
    a.join();
    int torn = strstr(buf, "(x") != nullptr;
    stdout->_IO_write_ptr = stdout->_IO_write_base;
    printf("torn=%d\n", torn);
}
