/* A variadic function with five named parameters (as the engine's HiLogPrint has) that forwards its va_list through two
 * levels to vsnprintf: strings, integers and doubles, few and many (register and stack) variable arguments. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static char out[512];

static __attribute__((noinline)) int level2(int level, const char *tag, const char *fmt, va_list ap) {
  char tmp[400];
  int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
  snprintf(out, sizeof out, "%d/%s: %s", level, tag, tmp);
  return n;
}
static __attribute__((noinline)) int level1(int type, int level, unsigned domain, const char *tag, const char *fmt, va_list ap) {
  (void)type; (void)domain;
  return level2(level, tag, fmt, ap);
}
static __attribute__((noinline)) int logprint(int type, int level, unsigned domain, const char *tag, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = level1(type, level, domain, tag, fmt, ap);
  va_end(ap);
  return r;
}

#define CHECK(expect, ...) do { logprint(1, 2, 3u, "tag", __VA_ARGS__); if (strcmp(out, expect)) { printf("FAIL: got '%s' want '%s'\n", out, expect); return 1; } } while (0)

int main(void) {
  CHECK("2/tag: plain", "plain");
  CHECK("2/tag: a=injectFrameCallback", "a=%s", "injectFrameCallback");
  CHECK("2/tag: 1 2 3", "%d %d %d", 1, 2, 3);
  CHECK("2/tag: 1 2 3 4 5 6 7 8 9", "%d %d %d %d %d %d %d %d %d", 1, 2, 3, 4, 5, 6, 7, 8, 9);
  CHECK("2/tag: x y z w v u t", "%s %s %s %s %s %s %s", "x", "y", "z", "w", "v", "u", "t");
  CHECK("2/tag: 1.5 2.5 3 s 4.5", "%.1f %.1f %d %s %.1f", 1.5, 2.5, 3, "s", 4.5);
  CHECK("2/tag: 1 b 2 d 3 f 4 h", "%d %s %d %s %d %s %d %s", 1, "b", 2, "d", 3, "f", 4, "h");
  puts("OK");
  return 0;
}
