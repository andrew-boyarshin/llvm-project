// N2: variables used by both bytecode and native code live in the CBC image;
// native code reaches them through a pointer slot.
#include <stdio.h>

long shared_g = 5;               // read and written by both sides
static long shared_static;       // internal, shared
volatile int feature_flag;       // written by native, read by bytecode
static const long table[4] = {10, 20, 30, 40}; // shared constant table

// Called from both sides: its static local is shared.
static long next_id(void) { static long id; return ++id; }

[[clang::cbc(native)]] void native_write(long v) { shared_g = v; shared_static = v + 1; feature_flag = 1; }
[[clang::cbc(native)]] long native_read(void) { return shared_g * 100 + shared_static; }
[[clang::cbc(native)]] long native_table(int i) { return table[i]; }
[[clang::cbc(native)]] long native_next_id(void) { return next_id(); }
[[clang::cbc(native)]] long *native_addr_g(void) { return &shared_g; }

int main(void) {
  if (native_read() != 500) { puts("bytecode init visible to native"); return 1; }
  native_write(7);
  if (shared_g != 7 || shared_static != 8 || !feature_flag) { puts("native writes visible"); return 2; }
  shared_g = 9; shared_static = 1;
  if (native_read() != 901) { puts("bytecode writes visible to native"); return 3; }
  if (native_table(2) != 30 || table[3] != 40) { puts("table"); return 4; }
  if (next_id() != 1 || native_next_id() != 2 || next_id() != 3) { puts("static local"); return 5; }
  if (native_addr_g() != &shared_g) { puts("address identity"); return 6; }
  puts("ok");
  return 0;
}
