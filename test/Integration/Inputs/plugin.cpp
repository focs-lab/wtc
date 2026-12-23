// A plugin: a second producer of the queue it is handed.
#include "plugin.h"
#include "include/c++/plugin_loader.h"

#include <cstring>
#include <thread>

static std::thread producer;
struct both : loader_object, plugin {
    void start(ints *q) override {
        producer = std::thread([q] { for (int i = 0; i < kEach; ++i) q->push(1); });
    }
    void stop() override { producer.join(); }
    void *metacast(const char *name) override {
        return std::strcmp(name, "plugin") ? nullptr : static_cast<plugin *>(this);
    }
};
static both one;

extern "C" {
void plugin_start(ints *q) { one.start(q); }
void plugin_stop() { one.stop(); }
void plugin_stop_with(void *) { one.stop(); }
plugin *plugin_create() { return &one; }
void *plugin_create_void() { return static_cast<plugin *>(&one); }
loader_object *plugin_instance() { return &one; }
extern const plugin_table plugin_functions = {plugin_start, plugin_stop};
}
