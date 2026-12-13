#pragma once

#include <atomic>
#include <cstdint>

// Counts buffer swaps where DISPFB1 is written, so none is lost between two
// polls of the window thread. Example: flips.note(regs.dispfb1);
class DisplayFlipCounter
{
public:
    void note(uint64_t dispfb) noexcept
    {
        if (m_shown.exchange(dispfb, std::memory_order_relaxed) != dispfb)
            m_flips.fetch_add(1u, std::memory_order_relaxed);
    }
    uint64_t count() const noexcept { return m_flips.load(std::memory_order_relaxed); }

private:
    std::atomic<uint64_t> m_shown{0u};
    std::atomic<uint64_t> m_flips{0u};
};
