#include "iop_spu2.h"

#include <algorithm>
#include <bit>

// Voices of IopSpu2: key on and off, the walk through the ADPCM blocks and
// the per-sample step. Registers are in iop_spu2_registers.cpp.
namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kBlockMask = (IopSpu2::kRamWords - 1u) & ~(kAdpcmBlockWords - 1u);
        constexpr uint32_t kCoreBytes = 0x400u;
        constexpr uint32_t kPitchOne = 0x1000u;
    }

    void IopSpu2::keyOn(uint32_t core, uint32_t mask)
    {
        for (uint32_t pending = mask & 0x00FFFFFFu; pending != 0u; pending &= pending - 1u)
        {
            const uint32_t index = static_cast<uint32_t>(std::countr_zero(pending));
            Voice &voice = m_voices[core][index];
            voice = {};
            // SSA; the loop address starts there until a block says otherwise.
            voice.blockAddress = address20(core * kCoreBytes + spu2reg::kVoiceAddresses + index * 12u) & kBlockMask;
            voice.loopAddress = voice.blockAddress;
            voice.envelope.keyOn();
            m_activeVoices[core] |= 1u << index;
            m_endFlags[core] &= ~(1u << index);
            ++m_activity.keyOns;
            // Key on cannot know if anyone will listen, so it always decodes.
            loadBlock(core, index, true);
            voice.currentSample = voice.decoded[0];
            voice.previousSample = voice.currentSample;
        }
    }

    void IopSpu2::keyOff(uint32_t core, uint32_t mask)
    {
        for (uint32_t pending = mask & m_activeVoices[core]; pending != 0u; pending &= pending - 1u)
        {
            m_voices[core][static_cast<uint32_t>(std::countr_zero(pending))].envelope.keyOff();
            ++m_activity.keyOffs;
        }
    }

    void IopSpu2::loadBlock(uint32_t core, uint32_t index, bool audible)
    {
        Voice &voice = m_voices[core][index];
        const uint32_t address = voice.blockAddress & kBlockMask;
        const uint8_t *block = reinterpret_cast<const uint8_t *>(&m_ram[address]);
        voice.blockFlags = adpcmBlockFlags(block);
        if ((voice.blockFlags & kAdpcmLoopStart) != 0u)
            voice.loopAddress = address;
        checkIrqAddress(address, kAdpcmBlockWords);
        if (audible)
            decodeAdpcmBlock(block, voice.history, voice.decoded.data());
        voice.sampleIndex = 0u;
    }

    bool IopSpu2::enterNextBlock(uint32_t core, uint32_t index, bool audible)
    {
        Voice &voice = m_voices[core][index];
        if ((voice.blockFlags & kAdpcmLoopEnd) != 0u)
        {
            m_endFlags[core] |= 1u << index;
            if ((voice.blockFlags & kAdpcmLoopRepeat) == 0u)
            {
                voice.envelope.stop();
                m_activeVoices[core] &= ~(1u << index);
                return false;
            }
            voice.blockAddress = voice.loopAddress;
        }
        else
        {
            voice.blockAddress = (voice.blockAddress + kAdpcmBlockWords) & kBlockMask;
        }
        loadBlock(core, index, audible);
        return true;
    }

    int32_t IopSpu2::stepVoice(uint32_t core, uint32_t index, bool audible)
    {
        Voice &voice = m_voices[core][index];
        const uint32_t params = core * kCoreBytes + spu2reg::kVoiceParams + index * 16u;
        const int32_t level = voice.envelope.tick(reg(params + 6u), reg(params + 8u));
        if (!voice.envelope.active())
        {
            m_activeVoices[core] &= ~(1u << index);
            return 0;
        }
        voice.pitchCounter += std::min<uint32_t>(reg(params + 4u), 0x3FFFu);
        while (voice.pitchCounter >= kPitchOne)
        {
            voice.pitchCounter -= kPitchOne;
            voice.previousSample = voice.currentSample;
            if (++voice.sampleIndex >= kAdpcmSamplesPerBlock && !enterNextBlock(core, index, audible))
                return 0;
            voice.currentSample = voice.decoded[voice.sampleIndex];
        }
        if (!audible)
            return 0;
        const int32_t fraction = static_cast<int32_t>(voice.pitchCounter);
        const int32_t sample = voice.previousSample + (((voice.currentSample - voice.previousSample) * fraction) >> 12);
        return (sample * level) >> 15;
    }
}
