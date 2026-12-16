/* The functions of the ABI-parity corpus. Compiled twice: natively (symbols n_*) and as CBC (symbols c_*), so that
   every call can be made across the boundary in both directions and between the two worlds. */
#include <stdint.h>
#include <stdarg.h>

#ifndef P
#error define P as the symbol prefix
#endif
#define CAT2(a, b) a##b
#define CAT(a, b) CAT2(a, b)
#define F(name) CAT(P, name)

typedef struct { int a, b; } S8;
typedef struct { long a, b; } S16;
typedef struct { long a, b, c; } S24;
typedef struct { char c[5]; } S5;
typedef struct { char c; short s; int i; } SMix;
typedef struct { float x, y; } HF2;
typedef struct { float x, y, z; } HF3;
typedef struct { double x, y; } HD2;
typedef struct { double x, y, z; } HD3;
typedef struct { double x, y, z, w; } HD4;
typedef struct { double d; long l; } DL;
typedef struct { long l; double d; } LD;
typedef struct { long v[20]; } Big;
typedef struct { long a, b; } __attribute__((aligned(16))) A16;
typedef __int128 I128;

static inline I128 mk128(long hi, long lo) { return ((I128)hi << 64) | (unsigned long)lo; }
static inline Big mkbig(long base) { Big b; for (int i = 0; i < 20; i++) b.v[i] = base * 100 + i; return b; }

#define FN(ret, name, params, ...) __attribute__((noinline)) ret F(name) params __VA_ARGS__

/* integer register boundaries */
FN(long, i5, (long a, long b, long c, long d, long e), { return a + 2*b + 3*c + 4*d + 5*e; })
FN(long, i6, (long a, long b, long c, long d, long e, long f), { return a + 2*b + 3*c + 4*d + 5*e + 6*f; })
FN(long, i7, (long a, long b, long c, long d, long e, long f, long g), { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g; })
FN(long, i9, (long a, long b, long c, long d, long e, long f, long g, long h, long i), { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i; })
FN(long, i11, (long a, long b, long c, long d, long e, long f, long g, long h, long i, long j, long k), { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j + 11*k; })
/* floating point */
FN(double, f9, (double a, double b, double c, double d, double e, double f, double g, double h, double i), { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i; })
FN(float, fl9, (float a, float b, float c, float d, float e, float f, float g, float h, float i, float j), { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j; })
FN(double, mix, (int a, double b, long c, float d, char e, double f, short g, long h, double i, long j, long k, double l, long m, double n), { return a + b + c + d + e + f + g + h + i + j + k + l + m + n; })
/* narrow integers */
FN(long, narrow, (signed char a, unsigned char b, short c, unsigned short d, _Bool e, int f), { return a * 3 + b * 5 + c * 7 + d * 11 + e * 13 + f; })
FN(signed char, rschar, (int x), { return (signed char)x; })
FN(unsigned short, rushort, (int x), { return (unsigned short)x; })
/* small aggregates by value */
FN(long, s8, (S8 s), { return s.a * 10 + s.b; })
FN(long, s16, (S16 s), { return s.a * 10 + s.b; })
FN(long, s24, (S24 s), { return s.a * 100 + s.b * 10 + s.c; })
FN(long, s5, (S5 s), { return s.c[0] + s.c[4] * 2; })
FN(long, smix, (SMix s), { return s.c + s.s * 3 + s.i * 7; })
FN(long, s16_edge, (long a, long b, long c, long d, long e, S16 s), { return a + b + c + d + e + s.a * 10 + s.b; })
FN(long, s16_edge2, (long a, long b, long c, long d, long e, long f, long g, S16 s), { return a + b + c + d + e + f + g + s.a * 10 + s.b; })
FN(double, hf2, (HF2 h), { return h.x * 10 + h.y; })
FN(double, hf3, (HF3 h), { return h.x * 100 + h.y * 10 + h.z; })
FN(double, hd2, (HD2 h), { return h.x * 10 + h.y; })
FN(double, hd3, (HD3 h), { return h.x * 100 + h.y * 10 + h.z; })
FN(double, hd4, (HD4 h), { return h.x * 1000 + h.y * 100 + h.z * 10 + h.w; })
FN(double, hd4_edge, (double a, double b, double c, double d, double e, HD4 h), { return a + b + c + d + e + h.x * 1000 + h.y * 100 + h.z * 10 + h.w; })
FN(double, hd4_edge2, (double a, double b, double c, double d, double e, double f, double g, double h8, HD4 h), { return a + b + c + d + e + f + g + h8 + h.x * 1000 + h.y * 100 + h.z * 10 + h.w; })
/* HFAs of floats that no longer fit in the registers: two members to a stack slot */
FN(double, hf_edge, (float a, float b, float c, float d, float e, float f, float g, HF2 p, HF3 q, float last), { return a + b + c + d + e + f + g + p.x * 10.0 + p.y * 100.0 + q.x * 1e3 + q.y * 1e4 + q.z * 1e5 + last * 1e6; })
FN(double, hf_edge2, (float a, float b, float c, float d, float e, float f, float g, float h8, HF3 p, HF2 q, float last), { return a + b + c + d + e + f + g + h8 + p.x * 10.0 + p.y * 100.0 + p.z * 1e3 + q.x * 1e4 + q.y * 1e5 + last * 1e6; })
FN(double, dl, (DL s), { return s.d * 10 + s.l; })
FN(double, ld, (LD s), { return s.d * 10 + s.l; })
FN(long, big, (Big b), { long t = 0; for (int i = 0; i < 20; i++) t += b.v[i] * (i + 1); return t; })
FN(long, big_mid, (long a, Big b, long c), { long t = a * 1000 + c; for (int i = 0; i < 20; i++) t += b.v[i]; return t; })
FN(long, a16, (long x, A16 s), { return x + s.a * 10 + s.b; })
/* __int128 */
FN(I128, i128add, (I128 a, I128 b), { return a + b; })
FN(long, i128_odd, (long x, I128 a), { return x + (long)(a >> 64) * 10 + (long)a; })
FN(long, i128_edge, (long a, long b, long c, long d, long e, I128 v), { return a + b + c + d + e + (long)(v >> 64) * 10 + (long)v; })
FN(long, i128_edge2, (long a, long b, long c, long d, long e, long f, long g, I128 v, long h), { return a + b + c + d + e + f + g + (long)(v >> 64) * 10 + (long)v + h * 100; })
/* aggregate results */
FN(S8, rs8, (int a, int b), { S8 s = {a, b}; return s; })
FN(S16, rs16, (long a, long b), { S16 s = {a, b}; return s; })
FN(S24, rs24, (long a, long b, long c), { S24 s = {a, b, c}; return s; })
FN(HF2, rhf2, (float a, float b), { HF2 h = {a, b}; return h; })
FN(HF3, rhf3, (float a, float b, float c), { HF3 h = {a, b, c}; return h; })
FN(HD2, rhd2, (double a, double b), { HD2 h = {a, b}; return h; })
FN(HD3, rhd3, (double a, double b, double c), { HD3 h = {a, b, c}; return h; })
FN(HD4, rhd4, (double a, double b, double c, double d), { HD4 h = {a, b, c, d}; return h; })
FN(DL, rdl, (double d, long l), { DL s = {d, l}; return s; })
FN(Big, rbig, (long base), { Big b; for (int i = 0; i < 20; i++) b.v[i] = base + i; return b; })
FN(A16, ra16, (long a, long b), { A16 s = {a, b}; return s; })
