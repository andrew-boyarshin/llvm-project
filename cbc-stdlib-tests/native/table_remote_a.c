// Remote CBC (agents/34): same exports as table_remote_b.c, different native tables ({nat_hidden_add}).
#include "../standalone/lib_a.c"
extern int nat_hidden_add(int);
int a_use_native(int x) { return nat_hidden_add(x); }
