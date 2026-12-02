/* A call before setjmp makes the landing pad reachable before the buffer address is computed, and a string constant in a
 * PHI next to the setjmp needs its address helper in the incoming block. Both were invalid IR in the CBC lowering. */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

struct S { char pad[300]; jmp_buf jb; int state; };

static __attribute__((noinline)) void note(const char *fmt, ...) { (void)fmt; }
static __attribute__((noinline)) void bail(struct S *s) { longjmp(s->jb, 3); }

static __attribute__((noinline)) const char *run(struct S *s, int mode) {
  note("start %d", mode);
  if (setjmp(s->jb)) return "jumped";
  if (mode == 1) bail(s);
  return mode ? "mode-one" : "mode-zero";
}

int main(void) {
  struct S s;
  memset(&s, 0, sizeof s);
  if (strcmp(run(&s, 1), "jumped") != 0 || strcmp(run(&s, 0), "mode-zero") != 0 || strcmp(run(&s, 2), "mode-one") != 0) {
    puts("FAIL");
    return 1;
  }
  puts("OK");
  return 0;
}
