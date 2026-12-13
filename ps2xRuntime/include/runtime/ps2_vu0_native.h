#pragma once

#include "runtime/ps2_vu1.h"

#include <cstdint>

// SOCOM CA VU0 routines as plain C++ (PS2X_VU0_NATIVE=1). They skip the whole
// VU0 machine setup, which costs far more than the few instructions they run.
namespace vu0native
{
    // code hash of the blob the capture names 8551b508082255b9.
    inline constexpr uint64_t kSocomBlobHash = 0x8551B508082255B9ull;
    inline constexpr uint32_t kTransformPointEntry = 0x00C0u;
    inline constexpr uint32_t kTransformPointExitPc = 0x0738u;

    // vf9.xyz = vf4*vf8.x + vf5*vf8.y + vf6*vf8.z + vf7, with ACC and flags.
    // False leaves `state` untouched. Example: if (transformPoint(state)) ...
    bool transformPoint(VU1State &state);
}
