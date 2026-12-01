// R5: declared native here, defined (without a mode) in l1_mode_decl_b.c.
[[clang::cbc(native)]] long f(long);
int main(void) { return f(1) == 2 ? 0 : 1; }
