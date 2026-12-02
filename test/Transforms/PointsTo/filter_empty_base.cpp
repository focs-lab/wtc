// The type filters (PointsTo.h) and an empty class: ClangIR gives an empty
// class one byte of padding and leaves an empty base out of a derived
// class's record, so an object of an empty class may be anywhere, and its
// member functions' `this` is not filtered. Each class here hands its box
// to code the pass does not see from a member function of a base, which
// must reach the derived object:
//   Plain: an empty CRTP base, the first member a long;
//   Two: two empty bases, the second's function used;
//   Offset: an empty base after a base that begins with a member of the
//     same type, so at a non-zero offset;
//   Virtual: an empty virtual base;
//   Full: a base that is not empty (a member of the record), a control;
//   Bytes: an empty base where the first member is storage of bytes, a
//     control that passed before too;
//   Repeated: the second of two subobjects of one empty class (through C),
//     at offset 1, inside the location that begins at 0;
//   Void: the base reached by a static_cast through void * (pointer-
//     interconvertible with the first base), of a constant too (Kept);
//   Member: a pointer to the base's member function called on the object;
//   Nested: an empty base of an empty base.
// Before, all but Virtual's, Full's and Bytes' boxes were not named by the
// outside.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir "--wtc-points-to=verdict=BoxPlain,BoxTwo,BoxOffset,BoxVirtual,BoxFull,BoxBytes,BoxRepeated,BoxVoid,BoxKept,BoxMember,BoxNested" -o /dev/null | FileCheck %s
extern "C" void ext(const void *);
struct BoxPlain { int n; };
struct BoxTwo { int n; };
struct BoxOffset { int n; };
struct BoxVirtual { int n; };
struct BoxFull { int n; };
struct BoxBytes { int n; };
struct BoxRepeated { int n; };
struct BoxVoid { int n; };
struct BoxKept { int n; };
struct BoxMember { int n; };
struct BoxNested { int n; };
template <class D> struct Publish {
    __attribute__((noinline)) void publish() const { ext(&static_cast<const D &>(*this).box); }
};
template <class D> struct Tag {};
template <class D> struct Second {
    __attribute__((noinline)) void publish() const { ext(&static_cast<const D &>(*this).box); }
};
template <class D> struct Counted {
    long count = 0;
    __attribute__((noinline)) void publish() const { ext(&static_cast<const D &>(*this).box); }
};
struct Plain : Publish<Plain> { long id; BoxPlain box; };
struct Two : Tag<Two>, Second<Two> { long id; BoxTwo box; };
template <class D> struct First { Publish<D> p; long v; };
struct Offset : First<Offset>, Publish<Offset> { long id; BoxOffset box; };
struct VBase {
    __attribute__((noinline)) void publish() const;
};
struct Virtual : virtual VBase { long id; BoxVirtual box; };
__attribute__((noinline)) void VBase::publish() const { ext(this); }
struct Full : Counted<Full> { long id; BoxFull box; };
struct Bytes : Publish<Bytes> { char name[8]; BoxBytes box; };
template <int> struct Hand {
    __attribute__((noinline)) void hand() const { ext(this); }
};
struct A6 : Hand<6> {};
struct B6 : A6 {};
struct C6 : A6 {};
struct Repeated : B6, C6 { long id; BoxRepeated box; };
struct Void : Hand<1> { long id; BoxVoid box; };
struct Kept : Hand<2> { long id; BoxKept box; };
struct Member : Hand<3> { long id; BoxMember box; };
struct E7 : Hand<7> {};
struct Nested : E7 { long id; BoxNested box; };
Repeated repeated;
Void voidCast;
constexpr Kept kept{{}, 2, {2}};
Member member;
Nested nested;
Plain plain;
Two two;
Offset offset;
Virtual virt;
Full full;
Bytes bytes;
int main() {
    plain.publish();
    two.publish();
    static_cast<const Publish<Offset> &>(offset).publish();
    virt.publish();
    full.publish();
    bytes.publish();
    static_cast<const C6 &>(repeated).hand();
    static_cast<const Hand<1> *>(static_cast<const void *>(&voidCast))->hand();
    static_cast<const Hand<2> *>(static_cast<const void *>(&kept))->hand();
    void (Member::*pmf)() const = &Hand<3>::hand;
    (member.*pmf)();
    nested.hand();
    return 0;
}

// CHECK-DAG: verdict BoxPlain: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxTwo: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxOffset: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxVirtual: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxFull: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxBytes: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxRepeated: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxVoid: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxKept: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxMember: 1 objects, 1 named by the outside
// CHECK-DAG: verdict BoxNested: 1 objects, 1 named by the outside
