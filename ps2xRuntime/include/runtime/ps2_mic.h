#pragma once

#include "ps2x/iop/iop_host.h"
#include "runtime/ps2_mic_file.h"
#include "runtime/ps2_mic_meter.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace ps2_mic
{
    inline constexpr size_t kDefaultRingCapacitySamples = 24000u; // ~0.5s at 48 kHz

    class Ps2MicRingBuffer
    {
    public:
        explicit Ps2MicRingBuffer(size_t capacitySamples = kDefaultRingCapacitySamples);

        void pushPcm(const int16_t *samples, size_t count, float gain = 1.0f);
        [[nodiscard]] uint32_t availableBytes() const;
        uint32_t popBytes(uint8_t *destination, uint32_t maxBytes);
        void clear();

    private:
        mutable std::mutex m_mutex;
        std::vector<int16_t> m_buffer;
        size_t m_head = 0u;
        size_t m_tail = 0u;
        size_t m_size = 0u;
    };

    class Ps2MicDevice final : public ps2x::iop::HeadsetAudioDevice
    {
    public:
        Ps2MicDevice(bool allowHardwareCapture, float gain);
        ~Ps2MicDevice() override;

        Ps2MicDevice(const Ps2MicDevice &) = delete;
        Ps2MicDevice &operator=(const Ps2MicDevice &) = delete;

        [[nodiscard]] bool available() const override { return true; }
        bool open(uint32_t sampleRate, uint32_t channels, uint32_t bitsPerSample) override;
        void close() override;
        void setRecording(bool active) override;
        [[nodiscard]] uint32_t availableRecordingBytes() const override;
        uint32_t readRecording(uint8_t *destination, uint32_t maxBytes) override;
        void setPlaybackActive(bool active) override;
        void writePlayback(const uint8_t *source, uint32_t bytes) override;
        [[nodiscard]] uint32_t remainingPlaybackBytes() const override { return 0u; }
        void setVolume(uint32_t channel, uint32_t volume) override;
        [[nodiscard]] uint32_t getVolume(uint32_t channel) const override;

        // Replaces the hardware capture, headless included.
        void useFileSource(Ps2MicFileSource source) { m_file = std::move(source); }

        Ps2MicRingBuffer &ringForTesting() { return m_ring; }

    private:
        struct CaptureImpl;

        void capture(const int16_t *samples, size_t count) const;
        void captureFromFile() const;

        bool m_allowHardwareCapture = false;
        float m_gain = 1.0f;
        std::atomic<bool> m_opened{false};
        std::atomic<bool> m_recording{false};
        std::atomic<bool> m_playbackActive{false};
        uint32_t m_volumes[2]{100u, 100u};
        uint32_t m_rate = 8000u;
        mutable Ps2MicRingBuffer m_ring;
        mutable Ps2MicMeter m_meter;
        mutable std::optional<Ps2MicFileSource> m_file;
        std::unique_ptr<CaptureImpl> m_capture;
    };
}
