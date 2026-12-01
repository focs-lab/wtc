// The type filters (PointsTo.h): a constant defined here, a string literal
// or a const object the front end initialises at compile time, holds the
// objects its type declares and no other (docs/lifting.md, "A constant
// holds only the objects its type declares"). Creating an object in one is
// undefined ([basic.life]), so neither its bytes nor a conversion of a
// pointer into it to a pointer to a class make it `this` of the class's
// member function, whole or collapsed; the constant's own object still is,
// and storage of bytes that is not constant still may hold any class that
// fits. A constant's empty base, which ClangIR's record leaves out, is
// still where the module's conversion puts it (named, a CRTP base over a
// char array); and a type_info defined here is still one through the
// conversion to std::type_info (typeid(Poly).name()). Before, both
// literals passed the filter.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <new>
#include <typeinfo>
int x, y, z;
void ext(void *);
struct Counted {
  int *p;
  void release() const { ext(p); }
};
const char *const lit = "a literal, sixteen bytes or more";
const char *const walked = "another literal, sixteen bytes or more";
constexpr Counted made{&z};
int w;
template <class D> struct Publish {
  __attribute__((noinline)) int *get() const { return static_cast<const D &>(*this).p; }
};
struct Labelled : Publish<Labelled> {
  char label[8];
  int *p;
};
constexpr Labelled labelled{{}, "label", &w};
struct Poly {
  virtual ~Poly() = default;
};
int *viaBase;
const char *typeName;
struct Named {
  long tag;
  char name[24];
};
constexpr Named named{1, "a name"};
__attribute__((noinline)) const char *step(const char *b, int n) { return b + n; }
__attribute__((noinline)) const char *bytesOf(const long *t, int n) {
  // A byte pointer made from another type's: its object collapses.
  return reinterpret_cast<const char *>(t) + n;
}
int main(int argc, char **) {
  Counted real{&x};
  const Counted *c = argc > 5 ? reinterpret_cast<const Counted *>(lit) : &real;
  c->release();
  const Counted *d = argc > 6 ? reinterpret_cast<const Counted *>(step(walked, argc)) : &made;
  d->release();
  const Counted *f = argc > 7 ? reinterpret_cast<const Counted *>(bytesOf(&named.tag, argc)) : &real;
  f->release();
  alignas(8) unsigned char buf[16];
  const Counted *e = new (buf) Counted{&y};
  e->release();
  viaBase = labelled.get();
  typeName = typeid(Poly).name();
  return 0;
}

// CHECK-DAG: points-to: Counted::release() const.this -> {@_ZL4made, main.buf, main.real}{{$}}
// CHECK-DAG: points-to: @viaBase -> {@w}{{$}}
// CHECK-DAG: points-to: @typeName -> {@_ZTS4Poly}{{$}}
