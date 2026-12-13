#pragma once

#include <cstdint>

// The VUs round toward zero, in SSE and in the x87 long double flag math.
// Writes both control words itself: fesetround cost 14 ns against 6 per scope.
// Example: { const VuRoundTowardZero rounding; runMicroprogram(); }
class VuRoundTowardZero
{
public:
    VuRoundTowardZero();
    ~VuRoundTowardZero();
    VuRoundTowardZero(const VuRoundTowardZero &) = delete;
    VuRoundTowardZero &operator=(const VuRoundTowardZero &) = delete;

private:
    uint32_t m_savedSseControl = 0u;
    int m_savedX87OrMode = 0;
};
