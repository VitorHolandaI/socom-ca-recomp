#include "runtime/ps2_mic.h"
#include "runtime/ps2_talk_indicator.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>

#if defined(PS2X_HAVE_MINIAUDIO)
#define MA_API static
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#include "miniaudio.h"
#endif

namespace ps2_mic
{
    namespace
    {
        int16_t applyGainSample(int16_t sample, float gain)
        {
            const float scaled = static_cast<float>(sample) * gain;
            const float clamped = std::clamp(scaled, -32768.0f, 32767.0f);
            return static_cast<int16_t>(std::lround(clamped));
        }

        int peakPercent(const int16_t *samples, size_t count)
        {
            int peak = 0;
            for (size_t i = 0u; i < count; ++i)
                peak = std::max(peak, std::abs(static_cast<int>(samples[i])));
            return peak * 100 / 32768;
        }

        bool micTraceEnabled()
        {
            static const bool trace = std::getenv("PS2X_TRACE_MIC") != nullptr;
            return trace;
        }
    }

    Ps2MicRingBuffer::Ps2MicRingBuffer(size_t capacitySamples)
        : m_buffer(std::max<size_t>(capacitySamples, 1u), 0)
    {
    }

    void Ps2MicRingBuffer::pushPcm(const int16_t *samples, size_t count, float gain)
    {
        if (!samples || count == 0u)
            return;
        std::lock_guard<std::mutex> lock(m_mutex);
        const size_t cap = m_buffer.size();
        for (size_t i = 0u; i < count; ++i)
        {
            if (m_size == cap)
            {
                m_tail = (m_tail + 1u) % cap;
                --m_size;
            }
            m_buffer[m_head] = applyGainSample(samples[i], gain);
            m_head = (m_head + 1u) % cap;
            ++m_size;
        }
    }

    uint32_t Ps2MicRingBuffer::availableBytes() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return static_cast<uint32_t>(m_size * sizeof(int16_t));
    }

    uint32_t Ps2MicRingBuffer::popBytes(uint8_t *destination, uint32_t maxBytes)
    {
        if (!destination || maxBytes < sizeof(int16_t))
            return 0u;
        std::lock_guard<std::mutex> lock(m_mutex);
        const size_t wantedSamples = maxBytes / sizeof(int16_t);
        const size_t samplesToCopy = std::min(wantedSamples, m_size);
        const size_t cap = m_buffer.size();
        for (size_t i = 0u; i < samplesToCopy; ++i)
        {
            const int16_t sample = m_buffer[m_tail];
            std::memcpy(destination + i * sizeof(int16_t), &sample, sizeof(int16_t));
            m_tail = (m_tail + 1u) % cap;
        }
        m_size -= samplesToCopy;
        return static_cast<uint32_t>(samplesToCopy * sizeof(int16_t));
    }

    void Ps2MicRingBuffer::clear()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_head = 0u;
        m_tail = 0u;
        m_size = 0u;
    }

    struct Ps2MicDevice::CaptureImpl
    {
#if defined(PS2X_HAVE_MINIAUDIO)
        ma_device device{};
        bool active = false;

        static void onData(ma_device *pDevice, void *pOutput, const void *pInput, ma_uint32 frameCount)
        {
            (void)pOutput;
            auto *self = static_cast<Ps2MicDevice *>(pDevice->pUserData);
            if (!self || !pInput || frameCount == 0u)
                return;
            if (!self->m_recording.load(std::memory_order_acquire))
                return;
            const auto *samples = static_cast<const int16_t *>(pInput);
            const size_t count = static_cast<size_t>(frameCount) * pDevice->capture.channels;
            self->capture(samples, count);
        }
#endif

#if defined(PS2X_HAVE_MINIAUDIO)
        // A failure leaves the headset silent, so it must show up in the log.
        void start(const ma_device_config &cfg)
        {
            ma_result result = ma_device_init(nullptr, &cfg, &device);
            if (result == MA_SUCCESS)
            {
                result = ma_device_start(&device);
                if (result != MA_SUCCESS)
                    ma_device_uninit(&device);
            }
            active = result == MA_SUCCESS;
            if (!active)
                std::cerr << "[mic] capture failed at " << cfg.sampleRate << " Hz: "
                          << ma_result_description(result) << std::endl;
            else if (micTraceEnabled())
                std::cerr << "[mic] capturing from '" << device.capture.name << "' at "
                          << cfg.sampleRate << " Hz" << std::endl;
        }
#endif
    };

    void Ps2MicDevice::capture(const int16_t *samples, size_t count) const
    {
        m_ring.pushPcm(samples, count, m_gain);
        sharedTalkIndicator().levelPercent.store(peakPercent(samples, count));
        if (!micTraceEnabled())
            return;
        if (const auto report = m_meter.onCaptured(samples, count, Ps2MicMeter::Clock::now()))
            std::cerr << *report << std::endl;
    }

    void Ps2MicDevice::captureFromFile() const
    {
        if (!m_file)
            return;
        const std::vector<int16_t> arrived = m_file->due(Ps2MicFileSource::Clock::now());
        if (!arrived.empty())
            capture(arrived.data(), arrived.size());
    }

    Ps2MicDevice::Ps2MicDevice(bool allowHardwareCapture, float gain)
        : m_allowHardwareCapture(allowHardwareCapture),
          m_gain(gain > 0.0f ? gain : 1.0f),
          m_capture(std::make_unique<CaptureImpl>())
    {
    }

    Ps2MicDevice::~Ps2MicDevice()
    {
        close();
    }

    bool Ps2MicDevice::open(uint32_t sampleRate, uint32_t channels, uint32_t bitsPerSample)
    {
        close();
        (void)bitsPerSample;
        m_ring.clear();
        m_opened.store(true, std::memory_order_release);
        sharedTalkIndicator().micOpen.store(true);
        m_rate = std::clamp<uint32_t>(sampleRate, 8000u, 48000u);

#if defined(PS2X_HAVE_MINIAUDIO)
        if (m_allowHardwareCapture && !m_file)
        {
            ma_device_config cfg = ma_device_config_init(ma_device_type_capture);
            cfg.capture.format = ma_format_s16;
            cfg.capture.channels = std::clamp<uint32_t>(channels, 1u, 2u);
            cfg.sampleRate = m_rate;
            cfg.dataCallback = CaptureImpl::onData;
            cfg.pUserData = this;
            m_capture->start(cfg);
        }
#else
        (void)channels;
#endif
        return true;
    }

    void Ps2MicDevice::close()
    {
        m_recording.store(false, std::memory_order_release);
        m_playbackActive.store(false, std::memory_order_release);
        m_opened.store(false, std::memory_order_release);
        sharedTalkIndicator().micOpen.store(false);
        sharedTalkIndicator().recording.store(false);
#if defined(PS2X_HAVE_MINIAUDIO)
        if (m_capture && m_capture->active)
        {
            ma_device_uninit(&m_capture->device);
            m_capture->active = false;
        }
#endif
        m_ring.clear();
    }

    void Ps2MicDevice::setRecording(bool active)
    {
        if (active && m_file && !m_recording.load(std::memory_order_acquire))
            m_file->restart(m_rate, Ps2MicFileSource::Clock::now());
        m_recording.store(active, std::memory_order_release);
        sharedTalkIndicator().recording.store(active);
        if (!active)
            m_ring.clear();
    }

    uint32_t Ps2MicDevice::availableRecordingBytes() const
    {
        if (!m_opened.load(std::memory_order_acquire) || !m_recording.load(std::memory_order_acquire))
            return 0u;
        captureFromFile();
        return m_ring.availableBytes();
    }

    uint32_t Ps2MicDevice::readRecording(uint8_t *destination, uint32_t maxBytes)
    {
        if (!m_opened.load(std::memory_order_acquire) || !m_recording.load(std::memory_order_acquire))
            return 0u;
        captureFromFile();
        const uint32_t copied = m_ring.popBytes(destination, maxBytes);
        m_meter.onRead(copied);
        return copied;
    }

    void Ps2MicDevice::setPlaybackActive(bool active)
    {
        m_playbackActive.store(active, std::memory_order_release);
    }

    void Ps2MicDevice::writePlayback(const uint8_t *source, uint32_t bytes)
    {
        (void)source;
        (void)bytes;
    }

    void Ps2MicDevice::setVolume(uint32_t channel, uint32_t volume)
    {
        if (channel < 2u)
            m_volumes[channel] = volume;
    }

    uint32_t Ps2MicDevice::getVolume(uint32_t channel) const
    {
        return channel < 2u ? m_volumes[channel] : 0u;
    }
}
