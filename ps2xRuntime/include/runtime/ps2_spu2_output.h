#pragma once

#include "ps2x/iop/iop_host.h"
#include "runtime/ps2_spu2_wav_dump.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Where the SPU2 frames go on the host: a short queue the sound device
// drains from its own thread, and the optional WAV dump. Raylib is not seen
// here; ps2_audio.cpp owns the device and calls pullFrames().
class Spu2FrameOutput final : public ps2x::iop::AudioFrameSink
{
public:
    static constexpr uint32_t kSampleRate = 48000u;
    static constexpr size_t kCapacityFrames = 9600u; // 0.2 s
    // Playback waits for this much, so bursts from the emulator do not click.
    static constexpr size_t kPrimeFrames = 2400u;
    // The emulated clock and the sound card never agree exactly: playback
    // runs up to 1% fast or slow to hold the queue at kPrimeFrames.
    static constexpr double kMaxRateAdjust = 0.01;

    Spu2FrameOutput();

    // Emulation thread.
    void submitFrames(const int16_t *interleaved, size_t frames) override;
    // Device thread: always fills `frames`, with silence where data is short.
    // Returns how many frames came from the queue.
    size_t pullFrames(int16_t *interleaved, size_t frames);

    void setDevicePlaying(bool playing) noexcept { m_devicePlaying.store(playing, std::memory_order_relaxed); }
    void startWavDump(const std::string &path, uint32_t seconds);
    void stopWavDump();

    // False means nobody hears the SPU2 and it may skip decoding and mixing.
    [[nodiscard]] bool listening() const noexcept
    {
        return m_devicePlaying.load(std::memory_order_relaxed) || m_dumping.load(std::memory_order_relaxed);
    }
    [[nodiscard]] size_t queuedFrames() const;
    [[nodiscard]] uint64_t droppedFrames() const noexcept { return m_dropped.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t silentFrames() const noexcept { return m_silent.load(std::memory_order_relaxed); }

private:
    void queueFrames(const int16_t *interleaved, size_t frames);
    [[nodiscard]] size_t resampleQueued(int16_t *interleaved, size_t frames);

    mutable std::mutex m_mutex;
    std::vector<int16_t> m_queue; // ring of kCapacityFrames stereo frames
    size_t m_readFrame = 0u;
    size_t m_queued = 0u;
    bool m_primed = false;
    double m_readFraction = 0.0; // position between two queued frames
    double m_smoothedFill = 0.0;
    std::atomic<bool> m_devicePlaying{false};
    std::atomic<bool> m_dumping{false};
    std::atomic<uint64_t> m_dropped{0u};
    std::atomic<uint64_t> m_silent{0u};
    Spu2WavDump m_wavDump; // touched only by the emulation thread once started
};
