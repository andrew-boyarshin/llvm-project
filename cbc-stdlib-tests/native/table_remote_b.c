// Same exports as table_remote_a.c; the native table is {nat_hidden_data} instead.
#include "../standalone/lib_a.c"
extern int nat_hidden_data;
int a_use_native(int x) { return nat_hidden_data + x; }
