// A hidden CBC function that native code calls: the link must not internalize it (agents/39 §10.4).
extern int native_caller(int);
__attribute__((visibility("hidden"), noinline)) int hid_cb(int x) { return x * 3 + 1; }
int main(void) { return native_caller(4) == 18 ? 0 : 1; }
