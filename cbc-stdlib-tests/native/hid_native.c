__attribute__((visibility("hidden"))) extern int hid_cb(int);
int native_caller(int x) { return hid_cb(x) + 5; }
