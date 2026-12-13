#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

class PS2Runtime;

// SOCOM CA has a native anamorphic "Wide Screen" option: it scales these two
// floats from 1.0 to 0.75 and expects the TV to stretch the picture to 16:9.
namespace ps2_widescreen
{
    inline constexpr uint32_t kAspectGlobals[2] = {0x0077FBE8u, 0x0078CBE8u};
    inline constexpr float kFullScreenFactor = 1.0f;
    inline constexpr float kWideScreenFactor = 0.75f;

    struct PresentRect
    {
        float x, y, width, height;
    };

    // Set by the SOCOM game override, so no other title has its memory read.
    inline std::atomic<bool> &socomLoaded()
    {
        static std::atomic<bool> loaded{false};
        return loaded;
    }

    inline void install(PS2Runtime &)
    {
        socomLoaded().store(true);
    }

    inline bool requested(const char *raw)
    {
        return raw != nullptr && raw[0] != '\0' && std::strcmp(raw, "0") != 0;
    }

    inline float aspectFactor(const uint8_t *rdram, size_t rdramSize, uint32_t addr)
    {
        float factor = 0.0f;
        if (rdram && addr + sizeof(factor) <= rdramSize)
            std::memcpy(&factor, rdram + addr, sizeof(factor));
        return factor;
    }

    inline bool gameIsWide(const uint8_t *rdram, size_t rdramSize)
    {
        return aspectFactor(rdram, rdramSize, kAspectGlobals[1]) == kWideScreenFactor;
    }

    // Only replaces an exact 1.0, so boot-time or unrelated data is never hit.
    inline void forceWide(uint8_t *rdram, size_t rdramSize)
    {
        for (const uint32_t addr : kAspectGlobals)
        {
            if (aspectFactor(rdram, rdramSize, addr) == kFullScreenFactor)
                std::memcpy(rdram + addr, &kWideScreenFactor, sizeof(kWideScreenFactor));
        }
    }

    // Letterboxed destination: the framebuffer's own shape, or 16:9 when wide.
    // Example: presentRect(1920, 1080, 640, 448, true) fills the whole screen.
    inline PresentRect presentRect(float screenW, float screenH, float srcW, float srcH, bool wide)
    {
        const float shapeW = wide ? 16.0f : srcW;
        const float shapeH = wide ? 9.0f : srcH;
        const float scale = std::min(screenW / shapeW, screenH / shapeH);
        const float width = shapeW * scale;
        const float height = shapeH * scale;
        return {(screenW - width) * 0.5f, (screenH - height) * 0.5f, width, height};
    }
}
