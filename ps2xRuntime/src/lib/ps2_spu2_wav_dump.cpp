#include "runtime/ps2_spu2_wav_dump.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace
{
    constexpr uint32_t kChannels = 2u;
    constexpr uint32_t kBytesPerFrame = kChannels * sizeof(int16_t);

    void put32(uint8_t *bytes, uint32_t value)
    {
        for (uint32_t i = 0u; i < 4u; ++i)
            bytes[i] = static_cast<uint8_t>(value >> (i * 8u));
    }

    void put16(uint8_t *bytes, uint16_t value)
    {
        bytes[0] = static_cast<uint8_t>(value);
        bytes[1] = static_cast<uint8_t>(value >> 8u);
    }
}

Spu2WavDump::~Spu2WavDump() { close(); }

uint32_t Spu2WavDump::parseSeconds(const char *text)
{
    if (text == nullptr || *text == '\0')
        return kDefaultSeconds;
    const std::string_view view(text);
    uint32_t seconds = 0u;
    const auto [end, error] = std::from_chars(view.data(), view.data() + view.size(), seconds);
    if (error != std::errc{} || end != view.data() + view.size() || seconds == 0u || seconds > 3600u)
        throw std::invalid_argument("PS2X_DUMP_AUDIO_WAV_SECONDS inválido: '" + std::string(view) +
                                    "', esperado inteiro de 1 a 3600");
    return seconds;
}

void Spu2WavDump::open(const std::string &path, uint32_t sampleRate, uint64_t maxFrames)
{
    close();
    m_file = std::fopen(path.c_str(), "wb");
    if (m_file == nullptr)
        throw std::runtime_error("PS2X_DUMP_AUDIO_WAV: não consegui criar '" + path + "': " +
                                 std::strerror(errno) + "; esperado caminho de arquivo gravável");
    m_path = path;
    m_sampleRate = sampleRate;
    m_maxFrames = maxFrames;
    m_frames = 0u;
    writeHeader();
}

// The runner leaves through _Exit, so the sizes are refreshed as it records.
void Spu2WavDump::writeHeader()
{
    std::array<uint8_t, kHeaderBytes> header{};
    const uint32_t dataBytes = static_cast<uint32_t>(m_frames * kBytesPerFrame);
    std::memcpy(header.data(), "RIFF", 4u);
    put32(header.data() + 4u, 36u + dataBytes);
    std::memcpy(header.data() + 8u, "WAVEfmt ", 8u);
    put32(header.data() + 16u, 16u);
    put16(header.data() + 20u, 1u); // PCM
    put16(header.data() + 22u, static_cast<uint16_t>(kChannels));
    put32(header.data() + 24u, m_sampleRate);
    put32(header.data() + 28u, m_sampleRate * kBytesPerFrame);
    put16(header.data() + 32u, static_cast<uint16_t>(kBytesPerFrame));
    put16(header.data() + 34u, 16u);
    std::memcpy(header.data() + 36u, "data", 4u);
    put32(header.data() + 40u, dataBytes);

    const bool written = std::fseek(m_file, 0L, SEEK_SET) == 0 &&
                         std::fwrite(header.data(), 1u, header.size(), m_file) == header.size() &&
                         std::fseek(m_file, 0L, SEEK_END) == 0 && std::fflush(m_file) == 0;
    if (!written)
        throw std::runtime_error("PS2X_DUMP_AUDIO_WAV: falha ao gravar o cabeçalho de '" + m_path + "': " +
                                 std::strerror(errno));
    m_headerFrames = m_frames;
}

void Spu2WavDump::append(const int16_t *interleaved, size_t frames)
{
    if (!recording())
        return;
    const size_t take = static_cast<size_t>(std::min<uint64_t>(frames, m_maxFrames - m_frames));
    if (std::fwrite(interleaved, kBytesPerFrame, take, m_file) != take)
        throw std::runtime_error("PS2X_DUMP_AUDIO_WAV: falha ao gravar " + std::to_string(take) +
                                 " frames em '" + m_path + "': " + std::strerror(errno));
    m_frames += take;
    if (m_frames - m_headerFrames >= m_sampleRate || m_frames == m_maxFrames)
        writeHeader();
}

void Spu2WavDump::close()
{
    if (m_file == nullptr)
        return;
    if (m_frames != m_headerFrames)
        writeHeader();
    std::fclose(m_file);
    m_file = nullptr;
}
