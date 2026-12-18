// Call-cost model (agents/31 §12.1): what a call across the bytecode/native
// boundary costs, and where native code pays off. Prints one line per measurement:
//   <name> <ns per operation>
// Build with -fcbc; on Android run as a library (-Dmain=cbc_test_main).
#include <stdio.h>
#include <time.h>

static double now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e9 + ts.tv_nsec;
}

__attribute__((noinline)) long bc_leaf(long x) { return x + 1; }
[[clang::cbc(native)]] __attribute__((noinline)) long nat_leaf(long x) { return x + 1; }

// native loop calling a bytecode function every iteration
[[clang::cbc(native)]] long nat_calls_bc(long n) {
  long s = 0;
  for (long i = 0; i < n; i++) s = bc_leaf(s);
  return s;
}
// native loop calling a native function every iteration
[[clang::cbc(native)]] long nat_calls_nat(long n) {
  long s = 0;
  for (long i = 0; i < n; i++) s = nat_leaf(s);
  return s;
}

// The same kernel in both modes, to see the break-even trip count.
#define KERNEL                                                              \
  long s = 0;                                                               \
  for (long i = 0; i < n; i++) s += (i * 2654435761u) ^ (s >> 3);           \
  return s;
__attribute__((noinline)) long bc_kernel(long n) { KERNEL }
[[clang::cbc(native)]] __attribute__((noinline)) long nat_kernel(long n) { KERNEL }

static volatile long sink;

static void report(const char *name, double ns, long ops) {
  printf("%-28s %10.1f ns/op\n", name, ns / (double)ops);
}

int main(void) {
  const long N = 200000;
  double t;

  t = now_ns(); { long s = 0; for (long i = 0; i < N; i++) s = bc_leaf(s); sink = s; }
  report("bytecode -> bytecode", now_ns() - t, N);

  t = now_ns(); { long s = 0; for (long i = 0; i < N; i++) s = nat_leaf(s); sink = s; }
  report("bytecode -> native", now_ns() - t, N);

  t = now_ns(); sink = nat_calls_bc(N);
  report("native -> bytecode (stub)", now_ns() - t, N);

  t = now_ns(); sink = nat_calls_nat(N * 20);
  report("native -> native", now_ns() - t, N * 20);

  // Break-even: one call of the kernel over m elements.
  for (long m = 1; m <= 4096; m *= 4) {
    long reps = 200000 / (m < 16 ? 1 : m / 8);
    if (reps < 50) reps = 50;
    t = now_ns(); for (long r = 0; r < reps; r++) sink = bc_kernel(m + (r & 1));
    double bc = (now_ns() - t) / reps;
    t = now_ns(); for (long r = 0; r < reps; r++) sink = nat_kernel(m + (r & 1));
    double nat = (now_ns() - t) / reps;
    printf("kernel m=%-5ld bytecode %9.1f ns  native %9.1f ns  (%s)\n", m, bc, nat,
           nat < bc ? "native wins" : "bytecode wins");
  }
  return 0;
}
