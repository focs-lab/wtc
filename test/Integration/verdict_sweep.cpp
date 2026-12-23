// The quick part of the verdict sweep (tools/verdict-sweep/README.md):
// small programs, one per way an address travels, a thread starts or an
// element is kept, compiled, run, and each verdict held against the run. It
// fails on a wrong verdict that known-failures.txt does not name, and on
// one it names that is right by now.
//
// REQUIRES: system-linux, x86_64-cir
//
// RUN: python3 %wtc_src/tools/verdict-sweep/sweep.py --quick -j 2 --wtc-cc "%wtc_cc" --clangxx %clangxx
