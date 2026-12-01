// wtc-cc takes two options of the lifting passes from WTC_LIFT_OPTIONS,
// work-budget=N and explain=true|false, and nothing else: a budget that is
// not a non-negative integer stops the build, and any other option is
// ignored with a warning (so it cannot override the closed world's).
//
// RUN: env WTC_LIFT_OPTIONS=work-budget=1x not %wtc_cc --lift %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BAD
// RUN: env WTC_LIFT_OPTIONS="open-world=true work-budget=5" %wtc_cc --lift %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=IGNORED
// RUN: %t.exe
//
// BAD: wtc-cc: WTC_LIFT_OPTIONS: work-budget needs a non-negative integer, not '1x'
// IGNORED: wtc-cc: warning: WTC_LIFT_OPTIONS: ignoring 'open-world=true' (only work-budget=N and explain=true|false)
int main() { return 0; }
