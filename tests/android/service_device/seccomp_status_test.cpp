// Run on Android. Simulate return codes without changing the device filter stack.
#include "seccomp_status.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
  using desk::SeccompStatus;
  const SeccompStatus ok{0, 19, 0, true};
  assert(ok.complete() && !ok.conflict_tid() && !strcmp(ok.scope(), "tsync"));
  const SeccompStatus conflict{19, 0, 0, false};
  assert(!conflict.complete() && conflict.conflict_tid() == 19);
  assert(!strcmp(conflict.state(), "failed") && !strcmp(conflict.scope(), "none"));
  const SeccompStatus partial{19, 18, 1, false};
  assert(!partial.complete() && partial.conflict_tid() == 19);
  assert(!strcmp(partial.state(), "partial") && !strcmp(partial.scope(), "thread-fallback"));
  const SeccompStatus mixed{0, 19, 1, true};
  assert(mixed.complete() && !strcmp(mixed.scope(), "thread-fallback"));
  const SeccompStatus error{-1, 5, 0, false};
  assert(!error.complete() && !error.conflict_tid() && !strcmp(error.state(), "partial"));
  assert(!(SeccompStatus{0, 0, 0, false}.complete()));
  assert(!(SeccompStatus{19, 19, 0, true}.complete()));
  puts("PASS seccomp status: 7 cases");
}
