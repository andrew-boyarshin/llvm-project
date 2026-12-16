/* X(name, return type, parameter list, argument list): one entry per function of funcs.h. */
#define CASES(X) \
 X(i5, long, (long a, long b, long c, long d, long e), (1, 2, 3, 4, 5)) \
 X(i6, long, (long a, long b, long c, long d, long e, long f), (1, 2, 3, 4, 5, 6)) \
 X(i7, long, (long a, long b, long c, long d, long e, long f, long g), (1, 2, 3, 4, 5, 6, 7)) \
 X(i9, long, (long a, long b, long c, long d, long e, long f, long g, long h, long i), (1, 2, 3, 4, 5, 6, 7, 8, 9)) \
 X(i11, long, (long a, long b, long c, long d, long e, long f, long g, long h, long i, long j, long k), (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11)) \
 X(f9, double, (double a, double b, double c, double d, double e, double f, double g, double h, double i), (1, 2, 3, 4, 5, 6, 7, 8, 9)) \
 X(fl9, float, (float a, float b, float c, float d, float e, float f, float g, float h, float i, float j), (1, 2, 3, 4, 5, 6, 7, 8, 9, 10)) \
 X(mix, double, (int a, double b, long c, float d, char e, double f, short g, long h, double i, long j, long k, double l, long m, double n), (1, 2.5, 3, 4.5f, 5, 6.5, 7, 8, 9.5, 10, 11, 12.5, 13, 14.5)) \
 X(narrow, long, (signed char a, unsigned char b, short c, unsigned short d, _Bool e, int f), (-3, 250, -300, 65000, 1, -7)) \
 X(rschar, signed char, (int x), (300)) \
 X(rushort, unsigned short, (int x), (-5)) \
 X(s8, long, (S8 s), ((S8){3, 4})) \
 X(s16, long, (S16 s), ((S16){3, 4})) \
 X(s24, long, (S24 s), ((S24){3, 4, 5})) \
 X(s5, long, (S5 s), ((S5){{1, 2, 3, 4, 5}})) \
 X(smix, long, (SMix s), ((SMix){1, 2, 3})) \
 X(s16_edge, long, (long a, long b, long c, long d, long e, S16 s), (1, 2, 3, 4, 5, (S16){6, 7})) \
 X(s16_edge2, long, (long a, long b, long c, long d, long e, long f, long g, S16 s), (1, 2, 3, 4, 5, 6, 7, (S16){8, 9})) \
 X(hf2, double, (HF2 h), ((HF2){1.5f, 2.5f})) \
 X(hf3, double, (HF3 h), ((HF3){1.5f, 2.5f, 3.5f})) \
 X(hd2, double, (HD2 h), ((HD2){1.5, 2.5})) \
 X(hd3, double, (HD3 h), ((HD3){1.5, 2.5, 3.5})) \
 X(hd4, double, (HD4 h), ((HD4){1.5, 2.5, 3.5, 4.5})) \
 X(hd4_edge, double, (double a, double b, double c, double d, double e, HD4 h), (1, 2, 3, 4, 5, (HD4){1.5, 2.5, 3.5, 4.5})) \
 X(hd4_edge2, double, (double a, double b, double c, double d, double e, double f, double g, double h8, HD4 h), (1, 2, 3, 4, 5, 6, 7, 8, (HD4){1.5, 2.5, 3.5, 4.5})) \
 X(hf_edge, double, (float a, float b, float c, float d, float e, float f, float g, HF2 p, HF3 q, float last), (1, 2, 3, 4, 5, 6, 7, (HF2){1.5f, 2.5f}, (HF3){3.5f, 4.5f, 5.5f}, 6.5f)) \
 X(hf_edge2, double, (float a, float b, float c, float d, float e, float f, float g, float h8, HF3 p, HF2 q, float last), (1, 2, 3, 4, 5, 6, 7, 8, (HF3){1.5f, 2.5f, 3.5f}, (HF2){4.5f, 5.5f}, 6.5f)) \
 X(dl, double, (DL s), ((DL){1.5, 7})) \
 X(ld, double, (LD s), ((LD){7, 1.5})) \
 X(big, long, (Big b), (mkbig(3))) \
 X(big_mid, long, (long a, Big b, long c), (7, mkbig(3), 9)) \
 X(a16, long, (long x, A16 s), (1, (A16){2, 3})) \
 X(i128add, I128, (I128 a, I128 b), (mk128(3, 4), mk128(5, 6))) \
 X(i128_odd, long, (long x, I128 a), (1, mk128(2, 3))) \
 X(i128_edge, long, (long a, long b, long c, long d, long e, I128 v), (1, 2, 3, 4, 5, mk128(6, 7))) \
 X(i128_edge2, long, (long a, long b, long c, long d, long e, long f, long g, I128 v, long h), (1, 2, 3, 4, 5, 6, 7, mk128(8, 9), 10)) \
 X(rs8, S8, (int a, int b), (3, 4)) \
 X(rs16, S16, (long a, long b), (3, 4)) \
 X(rs24, S24, (long a, long b, long c), (3, 4, 5)) \
 X(rhf2, HF2, (float a, float b), (1.5f, 2.5f)) \
 X(rhf3, HF3, (float a, float b, float c), (1.5f, 2.5f, 3.5f)) \
 X(rhd2, HD2, (double a, double b), (1.5, 2.5)) \
 X(rhd3, HD3, (double a, double b, double c), (1.5, 2.5, 3.5)) \
 X(rhd4, HD4, (double a, double b, double c, double d), (1.5, 2.5, 3.5, 4.5)) \
 X(rdl, DL, (double d, long l), (1.5, 7)) \
 X(rbig, Big, (long base), (11)) \
 X(ra16, A16, (long a, long b), (3, 4))
