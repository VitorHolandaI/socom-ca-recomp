#ifndef PS2_TARGET_FPS_H
#define PS2_TARGET_FPS_H

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>

// SOCOM CA paces itself by one word of guest RAM holding 30. Raising it is a
// test mode: parts of the game that step once per frame speed up.
namespace ps2_target_fps
{
    inline constexpr uint32_t kTargetAddress = 0x006A1078u;
    inline constexpr int32_t kGameDefault = 30;

    // Example: parse("60") == 60; parse(nullptr) is empty; "abc" throws.
    inline std::optional<int32_t> parse(const char *raw)
    {
        if (raw == nullptr || raw[0] == '\0')
            return std::nullopt;
        char *end = nullptr;
        const long value = std::strtol(raw, &end, 10);
        if (*end != '\0' || value < 30 || value > 60)
            throw std::invalid_argument("invalid PS2X_TARGET_FPS: '" + std::string(raw) + "', expected 30 to 60");
        return static_cast<int32_t>(value);
    }

    // Writes only over the game's own default, so it is safe before the word
    // exists and after a save state brings 30 back.
    inline void apply(uint8_t *rdram, size_t rdramSize, int32_t target)
    {
        int32_t current = 0;
        if (rdram == nullptr || kTargetAddress + sizeof(current) > rdramSize)
            return;
        std::memcpy(&current, rdram + kTargetAddress, sizeof(current));
        if (current == kGameDefault && target != kGameDefault)
            std::memcpy(rdram + kTargetAddress, &target, sizeof(target));
    }
}

#endif
