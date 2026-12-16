/* A basic block can have no instructions: after switch lowering at -O0, the default of a switch that is
   __builtin_unreachable() is one. A branch to it must land on the code that follows it. */
__attribute__((noinline, optnone)) int doit(int sel, int n, long *p) {
  switch (sel) {
  case 0: do *p += *p; while (--n); return 10;
  case 1: do *p += *p; while (--n); return 20;
  case 2: do *p += *p; while (--n); return 30;
  default: __builtin_unreachable();
  }
}
int main(void) { long v = 1; doit(0, 5, &v); if (v != 32) return 3; v = 1; doit(1, 5, &v); if (v != 32) return 4; v = 1; doit(2, 5, &v); return v != 32; }
