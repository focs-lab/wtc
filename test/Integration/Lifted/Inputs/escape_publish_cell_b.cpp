// The other file of escape_publish_cell.cpp, with DECLARED: publish, which
// the pass does not see, copies what the cell holds into the global.
extern void *g;
void publish(void **c) { g = *c; }
