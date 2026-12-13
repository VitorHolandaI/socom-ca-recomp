#pragma once

#include <algorithm>
#include <chrono>

namespace ps2_vblank
{
    // Late vblanks still repaid; enough to absorb one slow frame of a 30 FPS game.
    inline constexpr int kMaxBacklogPeriods = 2;

    // Host time of the vblank after the one due at `previous`. A fixed-step game
    // runs fast while old vblanks replay, so debt beyond the cap is dropped.
    inline std::chrono::steady_clock::time_point nextHostDeadline(
        std::chrono::steady_clock::time_point previous,
        std::chrono::steady_clock::time_point now,
        std::chrono::microseconds period)
    {
        return std::max(previous + period, now - kMaxBacklogPeriods * period);
    }
}
