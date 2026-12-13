#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ps2_mic
{
    // Stands in for the microphone so a voice command can be replayed headless.
    class Ps2MicFileSource
    {
    public:
        using Clock = std::chrono::steady_clock;

        explicit Ps2MicFileSource(std::vector<int16_t> samples) : m_samples(std::move(samples))
        {
            if (m_samples.empty())
                throw std::invalid_argument("mic file source: 0 samples, expected raw s16le mono audio");
        }

        // Example: Ps2MicFileSource::load("order.raw"), at the rate the game opens.
        static Ps2MicFileSource load(const std::string &path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
                throw std::runtime_error("mic file source: cannot open '" + path + "', expected raw s16le mono");
            const std::vector<char> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            std::vector<int16_t> samples(bytes.size() / sizeof(int16_t));
            for (size_t i = 0u; i < samples.size(); ++i)
                samples[i] = static_cast<int16_t>(static_cast<uint8_t>(bytes[2u * i]) |
                                                  (static_cast<uint8_t>(bytes[2u * i + 1u]) << 8u));
            return Ps2MicFileSource(std::move(samples));
        }

        void restart(uint32_t sampleRate, Clock::time_point now)
        {
            m_rate = sampleRate;
            m_start = now;
            m_delivered = 0u;
        }

        // Samples that "arrived" since the last call; the file repeats forever.
        std::vector<int16_t> due(Clock::time_point now)
        {
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - m_start).count();
            const uint64_t total = static_cast<uint64_t>(elapsed) * m_rate / 1000000u;
            std::vector<int16_t> out;
            for (; m_delivered < total; ++m_delivered)
                out.push_back(m_samples[m_delivered % m_samples.size()]);
            return out;
        }

    private:
        std::vector<int16_t> m_samples;
        uint32_t m_rate = 0u;
        Clock::time_point m_start{};
        uint64_t m_delivered = 0u;
    };
}
