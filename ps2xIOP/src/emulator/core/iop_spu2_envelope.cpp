#include "iop_spu2_envelope.h"

#include <algorithm>

namespace ps2x::iop::detail
{
    void Spu2Envelope::keyOn()
    {
        m_phase = Phase::Attack;
        m_level = 0;
        m_waited = 0u;
    }

    void Spu2Envelope::keyOff()
    {
        if (m_phase == Phase::Off)
            return;
        m_phase = Phase::Release;
        m_waited = 0u;
    }

    void Spu2Envelope::stop()
    {
        m_phase = Phase::Off;
        m_level = 0;
        m_waited = 0u;
    }

    Spu2Envelope::Rate Spu2Envelope::currentRate(uint16_t adsr1, uint16_t adsr2) const
    {
        switch (m_phase)
        {
        case Phase::Attack:
        {
            const uint32_t rate = (adsr1 >> 8u) & 0x7Fu;
            return {rate >> 2u, 7 - static_cast<int32_t>(rate & 3u), (adsr1 & 0x8000u) != 0u};
        }
        case Phase::Decay:
            return {(adsr1 >> 4u) & 0x0Fu, -8, true};
        case Phase::Sustain:
        {
            const uint32_t rate = (adsr2 >> 6u) & 0x7Fu;
            const bool decrease = (adsr2 & 0x4000u) != 0u;
            const int32_t fine = static_cast<int32_t>(rate & 3u);
            return {rate >> 2u, decrease ? -8 + fine : 7 - fine, (adsr2 & 0x8000u) != 0u};
        }
        case Phase::Release:
            return {adsr2 & 0x1Fu, -8, (adsr2 & 0x20u) != 0u};
        case Phase::Off:
            break;
        }
        return {0u, 0, false};
    }

    void Spu2Envelope::afterStep(uint16_t adsr1)
    {
        if (m_phase == Phase::Attack && m_level >= kMaxLevel)
            m_phase = Phase::Decay;
        else if (m_phase == Phase::Decay && m_level <= static_cast<int32_t>(((adsr1 & 0x0Fu) + 1u) * 0x800u))
            m_phase = Phase::Sustain;
        else if (m_phase == Phase::Release && m_level <= 0)
            m_phase = Phase::Off;
    }

    int32_t Spu2Envelope::tick(uint16_t adsr1, uint16_t adsr2)
    {
        if (m_phase == Phase::Off)
            return 0;
        const Rate rate = currentRate(adsr1, adsr2);
        // psx-spx "SPU ADSR": cycles = 1 << max(0, shift - 11), and the step
        // grows by 1 << max(0, 11 - shift).
        uint32_t cycles = 1u << (rate.shift > 11u ? std::min(rate.shift - 11u, 20u) : 0u);
        int32_t step = rate.stepValue << (rate.shift < 11u ? 11u - rate.shift : 0u);
        if (rate.exponential && rate.stepValue > 0 && m_level > 0x6000)
            cycles *= 4u;
        if (rate.exponential && rate.stepValue < 0)
            step = (step * m_level) >> 15;
        if (++m_waited < cycles)
            return m_level;
        m_waited = 0u;
        m_level = std::clamp(m_level + step, 0, kMaxLevel);
        afterStep(adsr1);
        return m_level;
    }
}
