// FLAGS: -O2
// Calls with more than the register arguments where the stack arguments are selects. The selects are expanded
// into several blocks after scheduling; the argument registers must not be live across them (CBC LowerCall
// stores the stack words before it copies the register arguments).
long sum8(long a, long b, long c, long d, long e, long f, long g, long h) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

__attribute__((noinline)) long call8(long x, long c1, long c2) {
  return sum8(x, x + 1, x + 2, x + 3, x + 4, x + 5, c1 ? x : 100, c2 ? 200 : x * 3);
}

int main(void) {
  volatile long x = 1, t = 1, f = 0;
  // 1 + 4 + 9 + 16 + 25 + 36 + 7 * 1 + 8 * 200
  if (call8(x, t, t) != 1 + 4 + 9 + 16 + 25 + 36 + 7 * 1 + 8 * 200)
    return 1;
  // 7 * 100 + 8 * 3
  if (call8(x, f, f) != 1 + 4 + 9 + 16 + 25 + 36 + 7 * 100 + 8 * 3)
    return 2;
  return 0;
}
