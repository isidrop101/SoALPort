/* Bodies for the CodeWarrior intrinsics declared in port/include/prelude.h.
 * Semantics follow the PowerPC instructions they stand for. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

double __fabs(double x) { return fabs(x); }
float __fabsf(float x) { return fabsf(x); }
double __fnabs(double x) { return -fabs(x); }
double __frsqrte(double x) { return 1.0 / sqrt(x); }
float __fres(float x) { return 1.0f / x; }
double __fsel(double a, double b, double c) { return a >= 0.0 ? b : c; }
int __abs(int x) { return x < 0 ? -x : x; }
int __labs(int x) { return x < 0 ? -x : x; }
int __cntlzw(unsigned int x) { return x ? __builtin_clz(x) : 32; }

/* PPC bit numbering: bit 0 = MSB.  Mask from mb to me inclusive (wraps). */
static uint32_t ppc_mask(int mb, int me) {
    uint32_t a = 0xFFFFFFFFu >> mb;
    uint32_t b = me == 31 ? 0 : 0xFFFFFFFFu >> (me + 1);
    return mb <= me ? a & ~b : a | ~b;
}
static uint32_t rotl(uint32_t x, int n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }

int __rlwinm(int rs, int sh, int mb, int me) { return (int)(rotl((uint32_t)rs, sh) & ppc_mask(mb, me)); }
int __rlwnm(int rs, int rb, int mb, int me) { return (int)(rotl((uint32_t)rs, rb & 31) & ppc_mask(mb, me)); }
int __rlwimi(int ra, int rs, int sh, int mb, int me) {
    uint32_t m = ppc_mask(mb, me);
    return (int)((rotl((uint32_t)rs, sh) & m) | ((uint32_t)ra & ~m));
}

/* Byte-reversed load/store: on the big-endian GC these write little-endian
 * bytes, which on a little-endian host is a plain native access. */
void __stwbrx(unsigned int v, void* base, int off) { memcpy((char*)base + off, &v, 4); }
void __sthbrx(unsigned short v, void* base, int off) { memcpy((char*)base + off, &v, 2); }
unsigned int __lwbrx(void* base, int off) { unsigned int v; memcpy(&v, (char*)base + off, 4); return v; }
unsigned short __lhbrx(void* base, int off) { unsigned short v; memcpy(&v, (char*)base + off, 2); return v; }
void* __memcpy(void* dst, const void* src, unsigned long n) { return memcpy(dst, src, n); }

/* MSL runtime helpers the game calls directly (region C, not compiled on PC). */
void __copy_mem(void* dst, const void* src, unsigned long n) { memmove(dst, src, n); }
void __fill_mem(void* dst, int val, unsigned long n) { memset(dst, val, n); }
