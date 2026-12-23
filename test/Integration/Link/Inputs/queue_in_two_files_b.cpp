#include "queue_in_two_files.h"
wtc::queue<long> answers;
[[gnu::used]] static int mark() { return 2; }
int mark_b() { return mark(); }
void forward() {
    for (int i = 0; i < 1000;)
        if (auto n = numbers.try_pop()) {
            answers.push(*n);
            ++i;
        }
}
