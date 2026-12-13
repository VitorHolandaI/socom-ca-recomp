#pragma once

#include "iop_spu2_adpcm.h"
#include "iop_spu2_envelope.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ps2x::iop::detail
{
    // Register offsets inside one core's 0x400 bytes (core 1 adds 0x400).
    namespace spu2reg
    {
        inline constexpr uint32_t kVoiceParams = 0x000u; // 16 bytes a voice
        inline constexpr uint32_t kVoiceMixDryLeft = 0x188u;
        inline constexpr uint32_t kVoiceMixDryRight = 0x190u;
        inline constexpr uint32_t kMixerEnable = 0x198u;
        inline constexpr uint32_t kAttributes = 0x19Au;
        inline constexpr uint32_t kIrqAddress = 0x19Cu;
        inline constexpr uint32_t kKeyOn = 0x1A0u;
        inline constexpr uint32_t kKeyOff = 0x1A4u;
        inline constexpr uint32_t kTransferAddress = 0x1A8u;
        inline constexpr uint32_t kTransferData = 0x1ACu;
        inline constexpr uint32_t kAutoDmaControl = 0x1B0u;
        inline constexpr uint32_t kVoiceAddresses = 0x1C0u; // 12 bytes a voice
        inline constexpr uint32_t kEndFlags = 0x340u;
        inline constexpr uint32_t kStatus = 0x344u;
        // Shared block: 0x28 bytes a core, starting at 0x760.
        inline constexpr uint32_t kMasterVolume = 0x760u;
        inline constexpr uint32_t kExternalVolume = 0x768u; // AVOL
        inline constexpr uint32_t kInputVolume = 0x76Cu;    // BVOL
        inline constexpr uint32_t kCoreVolumeStride = 0x28u;
        inline constexpr uint32_t kIrqInfo = 0x7C2u;

        inline constexpr uint16_t kAttributeIrqEnable = 0x0040u;
        inline constexpr uint16_t kStatusDmaReady = 0x0080u;
    }

    // SPU2 behind 0x1F900000: two cores of 24 ADPCM voices, sound RAM, the
    // DMA transfers and the AutoDMA stream. It knows nothing about the host:
    // IopMemory feeds it registers and DMA, the emulator calls advance().
    class IopSpu2
    {
    public:
        static constexpr uint32_t kCores = 2u;
        static constexpr uint32_t kVoicesPerCore = 24u;
        static constexpr uint32_t kRamWords = 0x100000u;
        static constexpr uint32_t kRegisterBytes = 0x800u;
        static constexpr uint32_t kAutoDmaChunkBytes = 1024u; // 512 left, 512 right
        static constexpr uint32_t kAutoDmaChunkFrames = 256u;
        static constexpr uint64_t kIopCyclesPerFrame = 768u; // 36.864 MHz / 48 kHz
        static constexpr uint64_t kIopCyclesPerSecond = 48000u * kIopCyclesPerFrame;

        enum class DmaOutcome
        {
            Ignored,
            Completed, // copied at once; the caller raises the channel interrupt
            Streaming, // AutoDMA: the interrupt comes from takeDmaInterrupt()
        };

        // What the guest asked of the chip since reset; PS2X_SPU2_TRACE logs it.
        struct Activity
        {
            uint64_t keyOns = 0u;
            uint64_t keyOffs = 0u;
            uint64_t dmaBytesIn = 0u;
            uint64_t dmaBytesOut = 0u;
            uint64_t dmaTransfers = 0u;      // manual ones, either direction
            uint32_t lastDmaAddress = 0u;    // sound RAM word of the last one
            uint64_t streamChunks = 0u;
            uint64_t dmaInterrupts = 0u;
            uint64_t spu2Interrupts = 0u;
            // "[spu2] kon=3 koff=1 dma_in=1024 dma_out=0 dma_n=1@02800 chunks=12 dma_irq=2 irq=0"
            [[nodiscard]] std::string line() const;
        };

        IopSpu2();
        void reset();
        [[nodiscard]] const Activity &activity() const noexcept { return m_activity; }
        [[nodiscard]] uint32_t activeVoices(uint32_t core) const noexcept { return m_activeVoices[core]; }

        [[nodiscard]] uint16_t read16(uint32_t offset) const;
        void write16(uint32_t offset, uint16_t value);

        // A started IOP DMA channel (4 for core 0, 7 for core 1).
        DmaOutcome startDma(uint32_t core, std::span<uint8_t> iopRam, uint32_t address, uint32_t bytes, bool toSpu2);

        // Runs `frames` samples of 48 kHz. With a buffer it writes stereo
        // frames; with nullptr it only keeps ENDX, NAX, envelopes and
        // interrupts moving, without decoding or mixing.
        void advance(uint32_t frames, int16_t *interleaved);

        [[nodiscard]] bool takeDmaInterrupt(uint32_t core);
        [[nodiscard]] bool takeSpu2Interrupt();
        [[nodiscard]] bool busy() const;
        // Where AutoDMA is reading in IOP RAM; libsd polls it as the MADR.
        [[nodiscard]] std::optional<uint32_t> streamCursor(uint32_t core) const;
        [[nodiscard]] std::span<const uint16_t> ram() const noexcept { return m_ram; }

    private:
        struct Voice
        {
            Spu2Envelope envelope;
            AdpcmHistory history;
            std::array<int16_t, kAdpcmSamplesPerBlock> decoded{};
            uint32_t loopAddress = 0u;
            uint32_t blockAddress = 0u;
            uint32_t pitchCounter = 0u;
            uint32_t sampleIndex = 0u;
            int32_t previousSample = 0;
            int32_t currentSample = 0;
            uint8_t blockFlags = 0u;
        };

        struct Stream
        {
            std::span<uint8_t> iopRam;
            std::array<int16_t, kAutoDmaChunkFrames * 2u> chunk{};
            uint32_t cursor = 0u;
            uint32_t remaining = 0u;
            uint32_t chunkFrame = kAutoDmaChunkFrames;
            bool reading = false;
            bool cursorValid = false;
        };

        struct Stereo
        {
            int32_t left = 0;
            int32_t right = 0;
        };

        [[nodiscard]] uint16_t &reg(uint32_t offset) { return m_registers[offset >> 1u]; }
        [[nodiscard]] uint16_t reg(uint32_t offset) const { return m_registers[offset >> 1u]; }
        [[nodiscard]] uint32_t address20(uint32_t offset) const;
        void setAddress20(uint32_t offset, uint32_t address);
        [[nodiscard]] uint16_t readVoiceAddress(uint32_t core, uint32_t offset) const;
        void writeCoreRegister(uint32_t core, uint32_t offset, uint16_t value);
        void writeVoiceAddress(uint32_t core, uint32_t offset, uint16_t value);

        void keyOn(uint32_t core, uint32_t mask);
        void keyOff(uint32_t core, uint32_t mask);
        void loadBlock(uint32_t core, uint32_t index, bool audible);
        [[nodiscard]] bool enterNextBlock(uint32_t core, uint32_t index, bool audible);
        [[nodiscard]] int32_t stepVoice(uint32_t core, uint32_t index, bool audible);
        [[nodiscard]] Stereo mixVoices(uint32_t core, bool audible);
        [[nodiscard]] Stereo mixCore(uint32_t core, Stereo external, bool audible);
        [[nodiscard]] Stereo nextStreamFrame(uint32_t core);
        [[nodiscard]] bool fetchStreamChunk(uint32_t core);
        void checkIrqAddress(uint32_t address, uint32_t words);

        std::vector<uint16_t> m_ram;
        std::array<uint16_t, kRegisterBytes / 2u> m_registers{};
        std::array<std::array<Voice, kVoicesPerCore>, kCores> m_voices{};
        std::array<Stream, kCores> m_streams{};
        std::array<uint32_t, kCores> m_activeVoices{};
        std::array<uint32_t, kCores> m_endFlags{};
        std::array<bool, kCores> m_dmaInterrupt{};
        bool m_spu2Interrupt = false;
        Activity m_activity;
    };
}
