#ifndef PS2_VU0_MACRO_FLAGS_H
#define PS2_VU0_MACRO_FLAGS_H

#include <cstdint>
#include <emmintrin.h>

// movemask devolve x no bit 0; o campo dest e o MAC usam x no bit 3.
inline uint32_t ps2Vu0LanesXHigh(__m128i laneMask)
{
    const int low = _mm_movemask_ps(_mm_castsi128_ps(laneMask));
    return static_cast<uint32_t>((0xF7B3D591E6A2C480ull >> (low * 4)) & 0xFull);
}

// Flags MAC/status de uma conta FMAC em modo macro (COP2). U e O não são
// modelados; denormal conta como zero, como no PS2. dest: x=8 y=4 z=2 w=1.
// Ex.: ps2Vu0RecordMacFlags(ctx->vu0_status, ctx->vu0_mac_flags, r, 0xD);
inline void ps2Vu0RecordMacFlags(uint16_t &status, uint32_t &mac, __m128 result, uint32_t dest)
{
    const __m128i bits = _mm_castps_si128(result);
    const __m128i exponent = _mm_and_si128(bits, _mm_set1_epi32(0x7F800000));
    const uint32_t zero = ps2Vu0LanesXHigh(_mm_cmpeq_epi32(exponent, _mm_setzero_si128())) & dest;
    const uint32_t sign = ps2Vu0LanesXHigh(_mm_srai_epi32(bits, 31)) & dest;
    const uint32_t current = (zero != 0u ? 0x1u : 0u) | (sign != 0u ? 0x2u : 0u);
    mac = zero | (sign << 4);
    // Bits 0..3 refletem esta conta; 6..9 (sticky) só acumulam.
    status = static_cast<uint16_t>((status & ~0xFu) | current | (current << 6));
}

#endif
