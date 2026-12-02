// The second file of call_virtual_anon.cpp: a class of an anonymous
// namespace of the same name as the first file's, of another base.
struct Box { int n; };
void run1(Box *x);
struct B2 {
    virtual ~B2() = default;
    virtual void g(int) {}
};
namespace {
struct Impl : B2 {
    void g(int) override {}
};
}
__attribute__((noinline)) void call2(B2 *b) { b->g(0); }
int main() {
    Box box{1};
    run1(&box);
    Impl i;
    call2(&i);
    return 0;
}
