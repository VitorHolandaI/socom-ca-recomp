#pragma once

#include <cstdint>

namespace ps2x::iop
{
    // The EE reports time block by block; running the IOP each time costs more
    // than the work. Collects cycles until `size`; 0 runs them at once.
    class IopCycleBatch
    {
    public:
        explicit IopCycleBatch(uint64_t size) : m_size(size) {}

        // Cycles to run now, or 0 while the batch is still filling.
        [[nodiscard]] uint64_t add(uint64_t cycles) noexcept
        {
            m_pending += cycles;
            return m_pending < m_size ? 0u : take();
        }

        // What is waiting; call before anything that looks at the IOP.
        [[nodiscard]] uint64_t take() noexcept
        {
            const uint64_t waiting = m_pending;
            m_pending = 0u;
            return waiting;
        }

    private:
        uint64_t m_size;
        uint64_t m_pending = 0u;
    };
}
