_Thread_local long tl;
[[clang::cbc(native)]] void native_set(void) { tl = 1; }
int main(void) { native_set(); return tl == 1 ? 0 : 1; }
