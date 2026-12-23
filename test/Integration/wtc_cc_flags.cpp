// Flags reach the compiler as given. A macro whose value ends like a file's
// name was taken for a file to link or to compile, and dropped with no error
// or refused; and -Werror stopped the build at the back end, to which an
// include directory means nothing.
//
// RUN: %wtc_cc -DEXT='".so"' -DOBJ='".o"' -DSRC='"a.cpp"' -Werror -I%S %s -o %t.exe
// RUN: %t.exe | FileCheck %s
//
// CHECK: .so .o a.cpp

#include <cstdio>

int main() { std::printf("%s %s %s\n", EXT, OBJ, SRC); }
