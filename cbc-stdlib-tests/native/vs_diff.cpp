// Symbols for the version-script differential (vs_diff.sh).
extern "C" {
int foo_a(int x) { return x + 1; }
int foo_b(int x) { return x + 2; }
int foobar(int x) { return x + 3; }
int bar(int x) { return x + 4; }
int baz_x(int x) { return x + 5; }
int baz_y(int x) { return x + 6; }
}
namespace ns {
int f(int x) { return x + 7; }
int f(char x) { return x + 8; }
int g(int x) { return x + 9; }
} // namespace ns
void *keep[] = {(void *)foo_a, (void *)foo_b, (void *)foobar, (void *)bar, (void *)baz_x, (void *)baz_y,
                (void *)(int (*)(int))ns::f, (void *)(int (*)(char))ns::f, (void *)ns::g};
