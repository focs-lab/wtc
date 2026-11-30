// The other file of filter_link_renamed.cpp: a class B of an anonymous
// namespace, of another layout; with BASE_TOO, a derived class reuses its
// tail padding, so this file has a record "(anonymous namespace)::B.base"
// too.
namespace {
#ifdef BASE_TOO
struct B {
    int x;

protected:
    char c;
};
struct E : B {
    char e;
};
#else
struct B {
    int x, y;
};
#endif
}  // namespace
void use();
int main() {
#ifdef BASE_TOO
    E e;
    (void)e;
#else
    B b{1, 2};
    (void)b;
#endif
    use();
    return 0;
}
