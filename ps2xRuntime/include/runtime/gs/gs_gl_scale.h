#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace gsglscale
{
    inline constexpr uint32_t kMinScale = 1u;
    inline constexpr uint32_t kMaxScale = 6u;
    inline constexpr uint32_t kMaxAniso = 16u;

    struct ScissorRect
    {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
    };

    inline uint32_t parseScale(const char *raw)
    {
        if (!raw || !*raw)
            return kMinScale;
        const long val = std::strtol(raw, nullptr, 10);
        if (val <= 1L)
            return kMinScale;
        return static_cast<uint32_t>(std::min<long>(val, kMaxScale));
    }

    inline uint32_t parseAniso(const char *raw)
    {
        if (!raw || !*raw)
            return 1u;
        const long val = std::strtol(raw, nullptr, 10);
        if (val <= 1L)
            return 1u;
        return static_cast<uint32_t>(std::min<long>(val, kMaxAniso));
    }

    inline uint32_t scaleDimension(uint32_t logical, uint32_t scale)
    {
        return logical * std::clamp(scale, kMinScale, kMaxScale);
    }

    inline ScissorRect scaleScissor(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint32_t scale)
    {
        const uint32_t s = std::clamp(scale, kMinScale, kMaxScale);
        const int sx = static_cast<int>(x0) * static_cast<int>(s);
        const int sy = static_cast<int>(y0) * static_cast<int>(s);
        const int sw = (x1 >= x0) ? (static_cast<int>(x1 - x0) + 1) * static_cast<int>(s) : 0;
        const int sh = (y1 >= y0) ? (static_cast<int>(y1 - y0) + 1) * static_cast<int>(s) : 0;
        return ScissorRect{sx, sy, sw, sh};
    }

    enum class PostMode : uint8_t
    {
        None = 0,
        Cas = 1,
        Fxaa = 2,
        Both = 3
    };

    inline PostMode parsePostMode(const char *raw)
    {
        if (!raw || !*raw)
            return PostMode::None;
        std::string s;
        for (const char *p = raw; *p; ++p)
            s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
        if (s == "cas")
            return PostMode::Cas;
        if (s == "fxaa")
            return PostMode::Fxaa;
        if (s == "both" || s == "fxaa+cas" || s == "cas+fxaa")
            return PostMode::Both;
        return PostMode::None;
    }
}
