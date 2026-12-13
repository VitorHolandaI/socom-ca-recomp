#pragma once

#include "runtime/ps2_vu1.h"

#include <cstdint>

namespace vu1flags
{
    // MAC, current STATUS bits and product sticky bits of one FMAC instruction.
    struct FmacFlagWords
    {
        uint32_t mac = 0u;
        uint32_t status = 0u;
        uint32_t sticky = 0u;
    };

    // Four lanes of exact flag math at once; saturates and flushes `result`.
    // False, with `result` untouched, when the scalar path has to decide.
    // Example: classifyFmacSimd(m_state, upper, dest, result, words);
    bool classifyFmacSimd(const VU1State &state, uint32_t upper, uint8_t dest,
                          float result[4], FmacFlagWords &words);
}
