struct S { long a, b; int i; unsigned char c; _Bool f; double d; };
extern long sink(long);
extern void use(struct S *);
extern long use2(long *, long);
extern void take(void (*)(void));
extern char far_blob[400000];
char big[300000];
long g1 = 5;
#define E __attribute__((visibility("default"), noinline))
static __attribute__((noinline)) void cb(void) { sink(77); }
E long p01_call(long x) { return sink(x) + 1; }
E long p02_tailcall(long x) { return sink(x); }
E long p03_local_addr_arg(void) { struct S s; use(&s); return 0; }
E long p04_local_load(void) { struct S s; use(&s); return s.b; }
E void p05_local_store(long v) { struct S s; s.b = v; use(&s); }
E long p06_field_load(struct S *p) { return p->b; }
E long *p07_field_addr(struct S *p) { return &p->b; }
E long p08_global_load(void) { big[sink(0)] = 1; return g1; }
E char *p09_global_addr(void) { return big; }
E void p10_fnptr(void) { take(cb); }
E int p11_bool_branch(struct S *p) { if (p->f) return sink(1); return 2; }
E long p12_byte_zext(struct S *p) { return p->c; }
E long p13_zext32(long x) { return (unsigned)sink(x); }
E double p14_fzero(void) { return 0.0; }
E float p15_fconst(void) { return 1.5f; }
E long p16_fcmp(double a, double b) { if (a < b) return sink(1); return 2; }
E unsigned long p17_hashmul(unsigned long x) { return x * 0x9ddfea08eb382d69ul; }
E int p18_add32(int x) { return x + 7; }
E void p19_zero_struct(struct S *p) { p->a = 0; p->b = 0; }
E void p20_copy16(struct S *p, struct S *q) { p->a = q->a; p->b = q->b; }
E long p21_masktest(long x) { if (x & 0x40000) return sink(1); return 2; }
int main(void) { return 0; }
