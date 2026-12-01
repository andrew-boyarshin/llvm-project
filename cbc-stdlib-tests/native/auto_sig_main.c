typedef float v4 __attribute__((vector_size(16)));
__attribute__((noinline, cbc(native))) v4 vadd(v4 a, v4 b) { return a + b; }
int main(void) { v4 a = {1,2,3,4}; v4 r = vadd(a, a); return (int)r[0] - 2; }
