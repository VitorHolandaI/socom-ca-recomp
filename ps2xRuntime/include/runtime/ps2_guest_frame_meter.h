#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>

// Frames counted by a word the game itself bumps once per pass of its main
// loop. GS FINISH events overcount when a game ends more than one list per
// frame (SOCOM CA sends two). Example: PS2X_GUEST_FRAME_COUNTER=0x78CBD0
namespace guestframes
{
    // RAM offset of the counter; empty when the variable is unset.
    inline std::optional<uint32_t> parseCounterAddress(const char *text, uint32_t ramBytes)
    {
        if (text == nullptr || *text == '\0')
            return std::nullopt;
        char *end = nullptr;
        const unsigned long long parsed = std::strtoull(text, &end, 0);
        const uint32_t offset = static_cast<uint32_t>(parsed) & 0x1FFFFFFFu;
        const bool wellFormed = end != text && *end == '\0' && parsed <= 0xFFFFFFFFull;
        if (!wellFormed || (offset & 3u) != 0u || offset > ramBytes - sizeof(uint32_t))
            throw std::invalid_argument("PS2X_GUEST_FRAME_COUNTER inválido: '" + std::string(text) +
                                        "', esperado endereço de uma palavra de 32 bits na RAM do EE, "
                                        "múltiplo de 4, como 0x78CBD0");
        return offset;
    }

    // Above any rate a game loop reaches; a bigger step is a loaded savestate.
    constexpr double kMaxFramesPerSecond = 480.0;

    class FrameCounterWindow
    {
    public:
        // Loop passes since the previous sample. Empty on the first sample and
        // when the counter stood still or jumped (savestate load, either way).
        std::optional<uint32_t> framesSince(uint32_t counter, double elapsedSeconds)
        {
            const bool advanced = m_sampled && counter > m_previous;
            const uint32_t frames = counter - m_previous;
            m_previous = counter;
            m_sampled = true;
            if (!advanced || static_cast<double>(frames) > kMaxFramesPerSecond * elapsedSeconds)
                return std::nullopt;
            return frames;
        }

    private:
        uint32_t m_previous = 0u;
        bool m_sampled = false;
    };

    // Feeds `window` with the counter at `offset` of the guest RAM. Empty
    // without an offset, so the caller falls back to its other frame count.
    inline std::optional<uint32_t> sampleFrames(FrameCounterWindow &window, const uint8_t *ram,
                                                std::optional<uint32_t> offset, double elapsedSeconds)
    {
        if (!offset.has_value())
            return std::nullopt;
        uint32_t counter = 0u;
        std::memcpy(&counter, ram + *offset, sizeof(counter));
        return window.framesSince(counter, elapsedSeconds);
    }
}
