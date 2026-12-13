#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

// PS2X_DUMP_AUDIO_WAV: writes the SPU2 output to a 16-bit stereo WAV so a
// headless run can prove, by numbers, that the game produced sound.
class Spu2WavDump
{
public:
    static constexpr uint32_t kHeaderBytes = 44u;
    static constexpr uint32_t kDefaultSeconds = 60u;

    Spu2WavDump() = default;
    ~Spu2WavDump();
    Spu2WavDump(const Spu2WavDump &) = delete;
    Spu2WavDump &operator=(const Spu2WavDump &) = delete;

    // Throws std::runtime_error when the file cannot be created.
    void open(const std::string &path, uint32_t sampleRate, uint64_t maxFrames);
    void append(const int16_t *interleaved, size_t frames);
    void close();

    [[nodiscard]] bool recording() const noexcept { return m_file != nullptr && m_frames < m_maxFrames; }
    [[nodiscard]] uint64_t frames() const noexcept { return m_frames; }

    // Seconds from PS2X_DUMP_AUDIO_WAV_SECONDS; throws std::invalid_argument
    // on anything that is not a whole number from 1 to 3600.
    [[nodiscard]] static uint32_t parseSeconds(const char *text);

private:
    void writeHeader();

    std::FILE *m_file = nullptr;
    std::string m_path;
    uint32_t m_sampleRate = 0u;
    uint64_t m_maxFrames = 0u;
    uint64_t m_frames = 0u;
    uint64_t m_headerFrames = 0u;
};
