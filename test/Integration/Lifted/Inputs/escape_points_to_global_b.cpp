// The other file of escape_points_to_global.cpp: it writes the global.
extern void *g_slot;
void forget_slot() { g_slot = nullptr; }
