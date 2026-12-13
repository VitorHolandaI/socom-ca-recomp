#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

// PS2X_PAD_AUTOCROSS: presses buttons by itself to get through the boot
// prompts with no pad, so a headless run can reach the game.
namespace padautocross
{
    inline constexpr uint32_t kPeriodTicks = 90u;
    inline constexpr uint32_t kPressTicks = 12u;
    inline constexpr uint32_t kPhaseTicks = 3u;
    inline constexpr uint16_t kNoButtons = 0xFFFFu; // active low
    inline constexpr uint16_t kLeft = 1u << 7u;
    inline constexpr uint16_t kCross = 1u << 14u;

    // Buttons to force at host tick `tick`, or nothing to leave the pad
    // alone. Any mode presses Cross; "continue" does Left, release, Cross,
    // release, to move RETRY -> CONTINUE and confirm it.
    [[nodiscard]] constexpr std::optional<uint16_t> buttonsAt(uint32_t tick, std::string_view mode)
    {
        const uint32_t pressTick = tick % kPeriodTicks;
        if (pressTick >= kPressTicks)
            return std::nullopt;
        if (mode != "continue")
            return static_cast<uint16_t>(~kCross);
        // 3 ticks a phase: at 30 FPS the game reads the pad every 2 ticks
        // and must see each press and each release at least once.
        switch ((pressTick / kPhaseTicks) % 4u)
        {
        case 0u:
            return static_cast<uint16_t>(~kLeft);
        case 2u:
            return static_cast<uint16_t>(~kCross);
        default:
            return kNoButtons;
        }
    }
}
