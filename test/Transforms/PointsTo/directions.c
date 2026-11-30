/* The audited list, directional (LibraryModels.h): memcpy copies field by
   field and names nothing; printf names the value %p prints, not one %d
   reads through; strtol's end pointer is into the string; fgets fills its
   buffer with what the outside makes; pthread_create hands the thread its
   argument, and pthread_join stores what the thread returned. None of them
   is a call of code the pass does not see.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
int a, b, c, d, e;
struct Pair { int *p, *q; };
static void *worker(void *arg) { return arg; }
int main(void) {
  struct Pair src = {&a, &b}, dst;
  memcpy(&dst, &src, sizeof dst);
  int *pa = &c, *pd = &d;
  printf("%p %d\n", (void *)pa, *pd);
  char text[16] = "42";
  char *end;
  long n = strtol(text, &end, 10);
  char line[32];
  fgets(line, sizeof line, stdin);
  struct Pair arg = {&e, 0};
  pthread_t t;
  void *res;
  pthread_create(&t, 0, worker, &arg);
  pthread_join(t, &res);
  return (int)n + (dst.p == 0) + (end == 0) + (res == 0);
}

// CHECK-DAG: points-to: main.dst -> {@a}{{$}}
// CHECK-DAG: points-to: main.dst+8 -> {@b}{{$}}
// CHECK-DAG: points-to: @c -> {outside}{{$}}
// CHECK-DAG: points-to: main.pd -> {@d}{{$}}
// CHECK-DAG: points-to: main.end -> {main.text, main.text+8}{{$}}
// CHECK-DAG: points-to: main.line -> {outside}{{$}}
// CHECK-DAG: points-to: main.line+24 -> {outside}{{$}}
// CHECK-DAG: points-to: worker.arg -> {main.arg}{{$}}
// CHECK-DAG: points-to: main.res -> {main.arg}{{$}}
// CHECK-NOT: points-to: @d ->
// CHECK: points-to: the outside names {@c, @stdin, outside}{{$}}
// CHECK: points-to: stats {{.*}} unknown-calls 0 not-modelled 0 outside-anything 0
