// A header's class that holds a class of an unnamed namespace is one type for
// the program, although each file has a class of its own to put into it. The
// compilers take it; three files, for the third is to agree with the first.
//
// RUN: %wtc_cc -O2 -I%S/Inputs %s %S/Inputs/namesake_held_2.cpp %S/Inputs/namesake_held_3.cpp -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK: specialised: constructor tag rewritten to spsc

#include "namesake_held.h"

engine shared;
long second_file();
long third_file();

int main() {
    shared.q.push(37);
    return second_file() == 42 && third_file() == 5 && shared.sum() == 5 ? 0 : 1;
}
