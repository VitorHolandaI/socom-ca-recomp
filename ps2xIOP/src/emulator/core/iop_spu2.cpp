#include "iop_spu2.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <utility>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kAddressMask = IopSpu2::kRamWords - 1u;
        constexpr uint32_t kCoreBytes = 0x400u;
        // MMIX: which sources a core lets into its dry output.
        constexpr uint16_t kMixVoicesLeft = 0x0800u;
        constexpr uint16_t kMixVoicesRight = 0x0400u;
        constexpr uint16_t kMixInputLeft = 0x0080u;
        constexpr uint16_t kMixInputRight = 0x0040u;
        constexpr uint16_t kMixExternalLeft = 0x0008u;
        constexpr uint16_t kMixExternalRight = 0x0004u;

        // VOLL/VOLR/MVOL: bit 15 clear is a fixed 15-bit volume. Sweeps are
        // not modelled: they jump to the end they were heading for.
        int32_t fixedVolume(uint16_t value)
        {
            if ((value & 0x8000u) == 0u)
                return static_cast<int16_t>(value << 1u);
            return (value & 0x2000u) != 0u ? 0 : 0x7FFF;
        }

        int32_t scale(int32_t sample, int32_t volume) { return (sample * volume) >> 15; }
    }

    IopSpu2::IopSpu2() : m_ram(kRamWords) {}

    std::string IopSpu2::Activity::line() const
    {
        char address[8]{};
        std::snprintf(address, sizeof(address), "%05X", lastDmaAddress);
        return "[spu2] kon=" + std::to_string(keyOns) + " koff=" + std::to_string(keyOffs) +
               " dma_in=" + std::to_string(dmaBytesIn) + " dma_out=" + std::to_string(dmaBytesOut) +
               " dma_n=" + std::to_string(dmaTransfers) + "@" + address +
               " chunks=" + std::to_string(streamChunks) + " dma_irq=" + std::to_string(dmaInterrupts) +
               " irq=" + std::to_string(spu2Interrupts);
    }

    void IopSpu2::reset()
    {
        std::fill(m_ram.begin(), m_ram.end(), uint16_t{0});
        m_registers.fill(0u);
        m_voices = {};
        m_streams = {};
        m_activeVoices.fill(0u);
        m_endFlags.fill(0u);
        m_dmaInterrupt.fill(false);
        m_spu2Interrupt = false;
        m_activity = {};
    }

    bool IopSpu2::busy() const
    {
        for (uint32_t core = 0u; core < kCores; ++core)
        {
            if (m_activeVoices[core] != 0u || m_streams[core].reading ||
                m_streams[core].chunkFrame < kAutoDmaChunkFrames)
                return true;
        }
        return false;
    }

    bool IopSpu2::takeDmaInterrupt(uint32_t core)
    {
        return core < kCores && std::exchange(m_dmaInterrupt[core], false);
    }

    bool IopSpu2::takeSpu2Interrupt() { return std::exchange(m_spu2Interrupt, false); }

    std::optional<uint32_t> IopSpu2::streamCursor(uint32_t core) const
    {
        if (core >= kCores || !m_streams[core].cursorValid)
            return std::nullopt;
        return m_streams[core].cursor;
    }

    void IopSpu2::checkIrqAddress(uint32_t address, uint32_t words)
    {
        for (uint32_t core = 0u; core < kCores; ++core)
        {
            const uint32_t base = core * kCoreBytes;
            if ((reg(base + spu2reg::kAttributes) & spu2reg::kAttributeIrqEnable) == 0u)
                continue;
            if (((address20(base + spu2reg::kIrqAddress) - address) & kAddressMask) >= words)
                continue;
            reg(spu2reg::kIrqInfo) |= static_cast<uint16_t>(4u << core);
            m_spu2Interrupt = true;
            ++m_activity.spu2Interrupts;
        }
    }

    IopSpu2::DmaOutcome IopSpu2::startDma(uint32_t core, std::span<uint8_t> iopRam, uint32_t address,
                                          uint32_t bytes, bool toSpu2)
    {
        if (core >= kCores || bytes == 0u || address > iopRam.size() || bytes > iopRam.size() - address)
            return DmaOutcome::Ignored;
        const uint32_t base = core * kCoreBytes;
        Stream &stream = m_streams[core];
        if (toSpu2 && (reg(base + spu2reg::kAutoDmaControl) & (1u << core)) != 0u)
        {
            stream.iopRam = iopRam;
            stream.cursor = address;
            stream.remaining = bytes;
            stream.reading = bytes >= kAutoDmaChunkBytes;
            stream.cursorValid = true;
            return DmaOutcome::Streaming;
        }

        stream.cursorValid = false;
        uint32_t target = address20(base + spu2reg::kTransferAddress);
        ++m_activity.dmaTransfers;
        m_activity.lastDmaAddress = target;
        const uint32_t words = bytes / 2u;
        if (toSpu2)
            checkIrqAddress(target, words);
        for (uint32_t i = 0u; i < words; ++i, target = (target + 1u) & kAddressMask)
        {
            if (toSpu2)
                std::memcpy(&m_ram[target], iopRam.data() + address + i * 2u, 2u);
            else
                std::memcpy(iopRam.data() + address + i * 2u, &m_ram[target], 2u);
        }
        setAddress20(base + spu2reg::kTransferAddress, target);
        reg(base + spu2reg::kStatus) |= spu2reg::kStatusDmaReady;
        (toSpu2 ? m_activity.dmaBytesIn : m_activity.dmaBytesOut) += bytes;
        return DmaOutcome::Completed;
    }

    bool IopSpu2::fetchStreamChunk(uint32_t core)
    {
        Stream &stream = m_streams[core];
        if (!stream.reading || stream.remaining < kAutoDmaChunkBytes)
        {
            stream.reading = false;
            return false;
        }
        std::memcpy(stream.chunk.data(), stream.iopRam.data() + stream.cursor, kAutoDmaChunkBytes);
        stream.cursor += kAutoDmaChunkBytes;
        stream.remaining -= kAutoDmaChunkBytes;
        stream.chunkFrame = 0u;
        ++m_activity.streamChunks;
        if (stream.remaining < kAutoDmaChunkBytes)
        {
            // libsd restarts the channel from this interrupt to keep looping.
            stream.reading = false;
            m_dmaInterrupt[core] = true;
            ++m_activity.dmaInterrupts;
        }
        return true;
    }

    IopSpu2::Stereo IopSpu2::nextStreamFrame(uint32_t core)
    {
        Stream &stream = m_streams[core];
        if (stream.chunkFrame >= kAutoDmaChunkFrames && !fetchStreamChunk(core))
            return {};
        const uint32_t frame = stream.chunkFrame++;
        return {stream.chunk[frame], stream.chunk[kAutoDmaChunkFrames + frame]};
    }

    IopSpu2::Stereo IopSpu2::mixCore(uint32_t core, Stereo external, bool audible)
    {
        const Stereo voices = mixVoices(core, audible);
        const Stereo input = nextStreamFrame(core);
        if (!audible)
            return {};
        const uint32_t base = core * kCoreBytes;
        const uint32_t volumes = core * spu2reg::kCoreVolumeStride;
        const uint16_t mix = reg(base + spu2reg::kMixerEnable);
        const auto inputVolume = [&](uint32_t offset)
        { return static_cast<int16_t>(reg(offset + volumes)); };
        Stereo sum;
        if ((mix & kMixVoicesLeft) != 0u)
            sum.left += voices.left;
        if ((mix & kMixVoicesRight) != 0u)
            sum.right += voices.right;
        if ((mix & kMixInputLeft) != 0u)
            sum.left += scale(input.left, inputVolume(spu2reg::kInputVolume));
        if ((mix & kMixInputRight) != 0u)
            sum.right += scale(input.right, inputVolume(spu2reg::kInputVolume + 2u));
        // Only core 1 has an external input: the output of core 0.
        if (core == 1u && (mix & kMixExternalLeft) != 0u)
            sum.left += scale(external.left, inputVolume(spu2reg::kExternalVolume));
        if (core == 1u && (mix & kMixExternalRight) != 0u)
            sum.right += scale(external.right, inputVolume(spu2reg::kExternalVolume + 2u));
        sum.left = scale(std::clamp(sum.left, -32768, 32767), fixedVolume(reg(spu2reg::kMasterVolume + volumes)));
        sum.right = scale(std::clamp(sum.right, -32768, 32767), fixedVolume(reg(spu2reg::kMasterVolume + volumes + 2u)));
        return sum;
    }

    void IopSpu2::advance(uint32_t frames, int16_t *interleaved)
    {
        if (!busy())
        {
            if (interleaved != nullptr)
                std::fill_n(interleaved, static_cast<size_t>(frames) * 2u, int16_t{0});
            return;
        }
        const bool audible = interleaved != nullptr;
        for (uint32_t frame = 0u; frame < frames; ++frame)
        {
            const Stereo first = mixCore(0u, {}, audible);
            const Stereo output = mixCore(1u, first, audible);
            if (!audible)
                continue;
            interleaved[frame * 2u] = static_cast<int16_t>(std::clamp(output.left, -32768, 32767));
            interleaved[frame * 2u + 1u] = static_cast<int16_t>(std::clamp(output.right, -32768, 32767));
        }
    }

    IopSpu2::Stereo IopSpu2::mixVoices(uint32_t core, bool audible)
    {
        const uint32_t base = core * kCoreBytes;
        const uint32_t dryLeft = reg(base + spu2reg::kVoiceMixDryLeft) |
                                 (static_cast<uint32_t>(reg(base + spu2reg::kVoiceMixDryLeft + 2u)) << 16u);
        const uint32_t dryRight = reg(base + spu2reg::kVoiceMixDryRight) |
                                  (static_cast<uint32_t>(reg(base + spu2reg::kVoiceMixDryRight + 2u)) << 16u);
        Stereo sum;
        for (uint32_t pending = m_activeVoices[core]; pending != 0u; pending &= pending - 1u)
        {
            const uint32_t index = static_cast<uint32_t>(std::countr_zero(pending));
            const int32_t sample = stepVoice(core, index, audible);
            if (!audible || sample == 0)
                continue;
            const uint32_t params = base + spu2reg::kVoiceParams + index * 16u;
            if ((dryLeft >> index) & 1u)
                sum.left += scale(sample, fixedVolume(reg(params)));
            if ((dryRight >> index) & 1u)
                sum.right += scale(sample, fixedVolume(reg(params + 2u)));
        }
        return sum;
    }
}
