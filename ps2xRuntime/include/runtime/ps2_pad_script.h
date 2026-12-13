#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// PS2X_PAD_SCRIPT: plays a fixed sequence of button presses, so a headless
// run can walk the menus into a mission. Example:
//   "w600 left cross w300 down down cross r1*120"
// `wN` waits N ticks, a name taps it (6 ticks down, 6 up), `name*N` holds
// it N ticks and `a+b` presses both. `walk` pushes the left stick forward.
// A tick is one turn of the host loop.
class PadScript
{
public:
    static constexpr uint32_t kTapTicks = 6u;
    static constexpr uint16_t kNoButtons = 0xFFFFu; // active low

    // Throws std::invalid_argument naming the token it could not read.
    explicit PadScript(std::string_view text);

    // Buttons to force at `tick`; nothing once the script is over.
    [[nodiscard]] std::optional<uint16_t> buttonsAt(uint64_t tick) const;
    [[nodiscard]] bool walkingAt(uint64_t tick) const;
    [[nodiscard]] uint64_t lengthTicks() const noexcept { return m_lengthTicks; }

private:
    struct Step
    {
        uint64_t endTick; // first tick after this step
        uint16_t buttons;
        bool walk;
    };

    void append(uint64_t ticks, uint16_t buttons, bool walk = false);
    [[nodiscard]] const Step *stepAt(uint64_t tick) const;

    std::vector<Step> m_steps;
    uint64_t m_lengthTicks = 0u;
};
