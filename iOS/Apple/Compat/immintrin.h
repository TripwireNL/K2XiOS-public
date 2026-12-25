#pragma once
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/x86/avx2.h>
#include <simde/x86/fma.h>
#ifndef __forceinline
#define __forceinline inline __attribute__((always_inline))
#endif
#define _MM_ROUND_NEAREST SIMDE_MM_ROUND_NEAREST
#define _MM_ROUND_TOWARD_ZERO SIMDE_MM_ROUND_TOWARD_ZERO
#define _MM_ROUND_UP SIMDE_MM_ROUND_UP
#define _MM_ROUND_DOWN SIMDE_MM_ROUND_DOWN
#undef _mm_slli_epi16
#define _mm_slli_epi16(a, n) simde_mm_sll_epi16(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_srli_epi16
#define _mm_srli_epi16(a, n) simde_mm_srl_epi16(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_srai_epi16
#define _mm_srai_epi16(a, n) simde_mm_sra_epi16(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_slli_epi32
#define _mm_slli_epi32(a, n) simde_mm_sll_epi32(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_srli_epi32
#define _mm_srli_epi32(a, n) simde_mm_srl_epi32(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_srai_epi32
#define _mm_srai_epi32(a, n) simde_mm_sra_epi32(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_slli_epi64
#define _mm_slli_epi64(a, n) simde_mm_sll_epi64(a, simde_mm_cvtsi32_si128((n) & 255))
#undef _mm_srli_epi64
#define _mm_srli_epi64(a, n) simde_mm_srl_epi64(a, simde_mm_cvtsi32_si128((n) & 255))
#ifndef _MM_FROUND_NO_EXC
#define _MM_FROUND_NO_EXC 8
#endif
// x86 RC bits 13:14 map to ARM FPCR bits 23:22 (reversed).
inline uint64_t readFP() {
    uint64_t r;
    asm volatile("mrs %0, fpcr" : "=r"(r));
    return r;
}
inline uint32_t guestCSR() {
    auto x = readFP();
    return 0x1f80 | ((x >> 10) & 0x2000) | ((x >> 8) & 0x4000) | ((x >> 24) & 1 ? 0x8040 : 0);
}
inline void setGuestCSR(uint32_t x) {
    auto r = (readFP() & ~(7ull << 22)) | ((x & 0x2000) << 10) | ((x & 0x4000) << 8) | ((x & 0x8000) << 9);
    asm volatile("msr fpcr, %0" ::"r"(r) : "memory");
}
#undef _mm_getcsr
#undef _mm_setcsr
#define _mm_getcsr() guestCSR()
#define _mm_setcsr(x) setGuestCSR(x)
// Preserve the single rounding of fused operations, and unordered compares.
#undef _mm_fmadd_sd
#undef _mm_fmsub_ps
#undef _mm_fnmadd_ps
#undef _mm_cmpnle_ps
#undef _mm_cmpnge_ps
inline __m128d _mm_fmadd_sd(__m128d a, __m128d b, __m128d c) {
    double result = __builtin_fma(a[0], b[0], c[0]);
    asm volatile("" : "+w"(result));
    return vsetq_lane_f64(result, a, 0);
}
inline __m128 _mm_fmsub_ps(__m128 a, __m128 b, __m128 c) { return vfmaq_f32(vnegq_f32(c), a, b); }
inline __m128 _mm_fnmadd_ps(__m128 a, __m128 b, __m128 c) { return vfmsq_f32(c, a, b); }
inline __m128 _mm_cmpnle_ps(__m128 a, __m128 b) { return (__m128)vmvnq_u32(vcleq_f32(a, b)); }
inline __m128 _mm_cmpnge_ps(__m128 a, __m128 b) { return (__m128)vmvnq_u32(vcgeq_f32(a, b)); }
