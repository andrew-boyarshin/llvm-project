long shared_g;
long *native_ptr = &shared_g;       // native-owned data holding a shared address
[[clang::cbc(native)]] long *get(void) { return native_ptr; }
int main(void) { shared_g = 1; return *get() == 1 ? 0 : 1; }
