#pragma once

#include <cstdint>

namespace ps2x::iop::detail
{
    // ADSR envelope of one SPU2 voice, stepped once per output sample.
    // Usage: keyOn(); then level = tick(adsr1, adsr2) every sample; keyOff().
    class Spu2Envelope
    {
    public:
        enum class Phase : uint8_t
        {
            Off,
            Attack,
            Decay,
            Sustain,
            Release,
        };

        static constexpr int32_t kMaxLevel = 0x7FFF;

        void keyOn();
        void keyOff();
        // Ends the voice at once, as a block with LOOP_END and no REPEAT does.
        void stop();
        int32_t tick(uint16_t adsr1, uint16_t adsr2);

        [[nodiscard]] Phase phase() const noexcept { return m_phase; }
        [[nodiscard]] int32_t level() const noexcept { return m_level; }
        [[nodiscard]] bool active() const noexcept { return m_phase != Phase::Off; }

    private:
        struct Rate
        {
            uint32_t shift;
            int32_t stepValue;
            bool exponential;
        };

        [[nodiscard]] Rate currentRate(uint16_t adsr1, uint16_t adsr2) const;
        void afterStep(uint16_t adsr1);

        Phase m_phase = Phase::Off;
        int32_t m_level = 0;
        uint32_t m_waited = 0;
    };
}
