#include "escape_in_library_template.h"

static void push_all(wtc::queue<int> *q) { for (int i = 0; i < 100000; ++i) q->push(i); }

client::client(wtc::queue<int> *q) : pusher(push_all, q) {}
std::thread *push_elsewhere(wtc::queue<int> *q) { return new std::thread(push_all, q); }
