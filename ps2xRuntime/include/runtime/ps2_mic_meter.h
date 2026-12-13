#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>

namespace ps2_mic
{
    // Tells apart "no voice reaches the mic" from "the game does not read it".
    class Ps2MicMeter
    {
    public:
        using Clock = std::chrono::steady_clock;

        void onRead(uint32_t bytes)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_reads;
            m_readBytes += bytes;
        }

        // Returns one report line per second of capture, e.g. for std::cerr.
        std::optional<std::string> onCaptured(const int16_t *samples, size_t count, Clock::time_point now)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_windowStart)
                m_windowStart = now;
            for (size_t i = 0u; i < count; ++i)
                m_peak = std::max(m_peak, std::abs(static_cast<int>(samples[i])));
            m_captured += count;
            if (now - *m_windowStart < std::chrono::seconds(1))
                return std::nullopt;
            std::string report = "[mic] captured=" + std::to_string(m_captured) +
                                 " samples peak=" + std::to_string(m_peak * 100 / 32768) +
                                 "% game_reads=" + std::to_string(m_reads) +
                                 " game_bytes=" + std::to_string(m_readBytes);
            m_windowStart = now;
            m_captured = 0u;
            m_peak = 0;
            m_reads = 0u;
            m_readBytes = 0u;
            return report;
        }

    private:
        std::mutex m_mutex;
        std::optional<Clock::time_point> m_windowStart;
        size_t m_captured = 0u;
        int m_peak = 0;
        uint32_t m_reads = 0u;
        uint64_t m_readBytes = 0u;
    };
}
