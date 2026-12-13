#include "iop_spu2_clock.h"

#include "ps2x/iop/iop_host.h"

#include <algorithm>

namespace ps2x::iop::detail
{
    IopSpu2Clock::Interrupts IopSpu2Clock::runTo(uint64_t iopCycle, IopSpu2 &spu2, AudioFrameSink *sink)
    {
        Interrupts interrupts;
        if (iopCycle < m_cycle)
            m_cycle = iopCycle; // the emulator was reset under us
        uint64_t due = (iopCycle - m_cycle) / IopSpu2::kIopCyclesPerFrame;
        if (due > kMaxBacklogFrames)
        {
            m_cycle += (due - kMaxBacklogFrames) * IopSpu2::kIopCyclesPerFrame;
            due = kMaxBacklogFrames;
        }
        while (due != 0u && !interrupts.any())
        {
            const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(due, kFramesPerStep));
            spu2.advance(frames, sink != nullptr ? m_frames.data() : nullptr);
            if (sink != nullptr)
                sink->submitFrames(m_frames.data(), frames);
            m_cycle += frames * IopSpu2::kIopCyclesPerFrame;
            due -= frames;
            for (uint32_t core = 0u; core < IopSpu2::kCores; ++core)
                interrupts.dma[core] = spu2.takeDmaInterrupt(core);
            interrupts.spu2 = spu2.takeSpu2Interrupt();
        }
        return interrupts;
    }
}
