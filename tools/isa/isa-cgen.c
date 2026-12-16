/*
 * Compiler-generated uses of Zba, Zbb, Zbs and Zcb for s31isatest.c. Compiled with
 * -march=rv32imac_zicsr_zifencei_zba_zbb_zbs_zcb; build.sh checks in the disassembly
 * that GCC used the instructions (cpop, clz, ctz, rev8, rol, min, maxu, andn, bset,
 * sh2add, sh3add, zext.h, sext.b; bext is not emitted for g_bext by GCC 14).
 */
#include <stdint.h>

typedef uint32_t u32;

u32 g_popcount(u32 a) { return __builtin_popcount(a); }
u32 g_clz(u32 a) { return a ? __builtin_clz(a) : 32; }
u32 g_ctz(u32 a) { return a ? __builtin_ctz(a) : 32; }
u32 g_bswap(u32 a) { return __builtin_bswap32(a); }
u32 g_rotl(u32 a, u32 s) { s &= 31; return (a << s) | (a >> (-s & 31)); }
u32 g_min(u32 a, u32 b) { return (int32_t)a < (int32_t)b ? a : b; }
u32 g_maxu(u32 a, u32 b) { return a > b ? a : b; }
u32 g_andn(u32 a, u32 b) { return a & ~b; }
u32 g_bset(u32 a, u32 b) { return a | (1u << (b & 31)); }
u32 g_bext(u32 a, u32 b) { return a >> (b & 31) & 1; }
u32 g_index(const u32 *p, u32 i) { return p[i]; }
u32 g_index8(const uint64_t *p, u32 i) { return (u32)(p[i] >> 32) ^ (u32)p[i]; }
u32 g_zexth(u32 a) { return (uint16_t)a; }
u32 g_sextb(u32 a) { return (u32)(int32_t)(int8_t)a; }
u32 g_not(u32 a) { return ~a; }
