#pragma once

#include <cstdint>
#include <cstring>

namespace vu1flags
{
    // ADD/SUB/MUL in every operand form: one operation, so the truncated float
    // brackets the exact value. MADD/MSUB round twice and can hide cancellation.
    inline bool isSingleOperationFmac(uint32_t upper)
    {
        const uint32_t op = upper & 0x3Fu;
        const uint32_t index = op >= 0x3Cu ? ((upper & 3u) | ((upper >> 4) & 0x7Cu)) : op;
        constexpr uint64_t kSingleOps = 0x00000000000000FFull | (0xFull << 0x18) |
                                        (1ull << 0x1C) | (1ull << 0x1E) | (1ull << 0x20) |
                                        (1ull << 0x22) | (1ull << 0x24) | (1ull << 0x26) |
                                        (1ull << 0x28) | (1ull << 0x2A) | (1ull << 0x2C);
        return index < 64u && ((kSingleOps >> index) & 1ull) != 0u;
    }

    // True when |value| lies strictly between FLT_MIN and FLT_MAX: the exact
    // result is then in range too, so the only possible flag is the sign.
    inline bool isStrictlyInNormalRange(float value)
    {
        uint32_t bits = 0u;
        std::memcpy(&bits, &value, sizeof(bits));
        const uint32_t magnitude = bits & 0x7FFFFFFFu;
        return magnitude > 0x00800000u && magnitude < 0x7F7FFFFFu;
    }
}
