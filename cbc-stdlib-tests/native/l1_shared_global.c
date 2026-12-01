long shared_g;
[[clang::cbc(native)]] void native_set(void) { shared_g = 1; }
int main(void) { native_set(); return shared_g == 1 ? 0 : 1; }
