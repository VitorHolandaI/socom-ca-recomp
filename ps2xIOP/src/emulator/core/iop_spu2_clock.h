#pragma once

#include "iop_spu2.h"

#include <array>
#include <cstdint>

namespace ps2x::iop
{
    class AudioFrameSink;
}

namespace ps2x::iop::detail
{
    // Runs the SPU2 on the IOP clock: one frame every 768 cycles. The
    // emulator loop calls runTo() and raises the interrupts it returns.
    class IopSpu2Clock
    {
    public:
        static constexpr uint32_t kFramesPerStep = 64u;
        // Past this backlog (0.1 s) the excess is dropped, not caught up.
        static constexpr uint64_t kMaxBacklogFrames = 4800u;

        struct Interrupts
        {
            std::array<bool, IopSpu2::kCores> dma{};
            bool spu2 = false;
            [[nodiscard]] bool any() const noexcept { return dma[0] || dma[1] || spu2; }
        };

        void reset() noexcept { m_cycle = 0u; }

        // Advances the chip up to `iopCycle`, handing the frames to `sink`
        // (nullptr: nobody listens, nothing is mixed). It stops early at an
        // interrupt, so the handler runs before more data is consumed.
        Interrupts runTo(uint64_t iopCycle, IopSpu2 &spu2, AudioFrameSink *sink);

        // Cycle at which the next step is worth waking an idle IOP for.
        [[nodiscard]] uint64_t nextStepCycle() const noexcept
        {
            return m_cycle + kFramesPerStep * IopSpu2::kIopCyclesPerFrame;
        }

    private:
        uint64_t m_cycle = 0u;
        std::array<int16_t, kFramesPerStep * 2u> m_frames{};
    };
}
