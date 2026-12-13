#include "runtime/ps2_spu2_output.h"

#include <algorithm>
#include <cstring>

Spu2FrameOutput::Spu2FrameOutput() : m_queue(kCapacityFrames * 2u) {}

void Spu2FrameOutput::startWavDump(const std::string &path, uint32_t seconds)
{
    m_wavDump.open(path, kSampleRate, static_cast<uint64_t>(seconds) * kSampleRate);
    m_dumping.store(true, std::memory_order_relaxed);
}

void Spu2FrameOutput::stopWavDump()
{
    m_dumping.store(false, std::memory_order_relaxed);
    m_wavDump.close();
}

size_t Spu2FrameOutput::queuedFrames() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_queued;
}

void Spu2FrameOutput::submitFrames(const int16_t *interleaved, size_t frames)
{
    if (m_dumping.load(std::memory_order_relaxed))
    {
        m_wavDump.append(interleaved, frames);
        if (!m_wavDump.recording())
            stopWavDump();
    }
    if (m_devicePlaying.load(std::memory_order_relaxed))
        queueFrames(interleaved, frames);
}

void Spu2FrameOutput::queueFrames(const int16_t *interleaved, size_t frames)
{
    if (frames > kCapacityFrames)
    {
        m_dropped.fetch_add(frames - kCapacityFrames, std::memory_order_relaxed);
        interleaved += (frames - kCapacityFrames) * 2u;
        frames = kCapacityFrames;
    }
    const std::lock_guard<std::mutex> lock(m_mutex);
    // The emulator ran ahead of the device: the oldest sound goes.
    if (const size_t overflow = m_queued + frames > kCapacityFrames ? m_queued + frames - kCapacityFrames : 0u)
    {
        m_readFrame = (m_readFrame + overflow) % kCapacityFrames;
        m_queued -= overflow;
        m_dropped.fetch_add(overflow, std::memory_order_relaxed);
    }
    const size_t writeFrame = (m_readFrame + m_queued) % kCapacityFrames;
    const size_t first = std::min(frames, kCapacityFrames - writeFrame);
    std::memcpy(&m_queue[writeFrame * 2u], interleaved, first * 2u * sizeof(int16_t));
    std::memcpy(m_queue.data(), interleaved + first * 2u, (frames - first) * 2u * sizeof(int16_t));
    m_queued += frames;
    if (!m_primed && m_queued >= kPrimeFrames)
    {
        m_primed = true;
        m_readFraction = 0.0;
        m_smoothedFill = static_cast<double>(m_queued);
    }
}

// Linear resampling at a speed that leans toward the target fill. Needs two
// queued frames to interpolate; called with the mutex held.
size_t Spu2FrameOutput::resampleQueued(int16_t *interleaved, size_t frames)
{
    constexpr double kFillSmoothing = 0.05; // the fill jumps with every emulator burst
    m_smoothedFill += (static_cast<double>(m_queued) - m_smoothedFill) * kFillSmoothing;
    const double target = static_cast<double>(kPrimeFrames);
    const double step = 1.0 + kMaxRateAdjust * std::clamp((m_smoothedFill - target) / target, -1.0, 1.0);
    size_t produced = 0u;
    for (; produced < frames && m_queued >= 2u; ++produced)
    {
        const int16_t *const current = &m_queue[m_readFrame * 2u];
        const int16_t *const next = &m_queue[((m_readFrame + 1u) % kCapacityFrames) * 2u];
        for (size_t channel = 0u; channel < 2u; ++channel)
            interleaved[produced * 2u + channel] =
                static_cast<int16_t>(current[channel] + (next[channel] - current[channel]) * m_readFraction);
        m_readFraction += step;
        while (m_readFraction >= 1.0 && m_queued >= 2u)
        {
            m_readFraction -= 1.0;
            m_readFrame = (m_readFrame + 1u) % kCapacityFrames;
            --m_queued;
        }
    }
    return produced;
}

size_t Spu2FrameOutput::pullFrames(int16_t *interleaved, size_t frames)
{
    size_t taken = 0u;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (m_primed)
        {
            taken = resampleQueued(interleaved, frames);
            // Ran dry: wait for a cushion again instead of stuttering.
            m_primed = taken == frames;
        }
    }
    std::fill_n(interleaved + taken * 2u, (frames - taken) * 2u, int16_t{0});
    m_silent.fetch_add(frames - taken, std::memory_order_relaxed);
    return taken;
}
