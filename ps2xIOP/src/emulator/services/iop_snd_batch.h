#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2x::iop::detail
{
    // One entry of 989snd's command batch (RPC 0x123456 fn 77).
    struct SoundBatchCommand
    {
        uint32_t id = 0;
        std::vector<uint32_t> words;
    };

    // Layout read by 989snd at 0x3717c: int32 count, then per command
    // int16 id, int16 argument bytes, arguments padded to 4 bytes.
    inline std::vector<SoundBatchCommand> parseSoundBatch(std::span<const uint8_t> batch)
    {
        const auto fail = [&](const std::string &what)
        {
            return std::runtime_error("lote 989snd invalido: " + what + " em " + std::to_string(batch.size()) +
                                      " bytes, esperado int32 n + n x (int16 cmd, int16 bytes, args)");
        };
        if (batch.size() < 4u)
            throw fail("sem contagem");
        int32_t count = 0;
        std::memcpy(&count, batch.data(), sizeof(count));
        std::vector<SoundBatchCommand> commands;
        size_t at = 4u;
        for (int32_t i = 0; i < count; ++i)
        {
            if (at + 4u > batch.size())
                throw fail("cabecalho " + std::to_string(i) + " de " + std::to_string(count) + " cortado");
            uint16_t id = 0;
            uint16_t argumentBytes = 0;
            std::memcpy(&id, batch.data() + at, sizeof(id));
            std::memcpy(&argumentBytes, batch.data() + at + 2u, sizeof(argumentBytes));
            at += 4u;
            const size_t padded = (static_cast<size_t>(argumentBytes) + 3u) & ~size_t{3u};
            if (at + padded > batch.size())
                throw fail("cmd=" + std::to_string(id) + " pede " + std::to_string(argumentBytes) + " bytes");
            SoundBatchCommand command{id, std::vector<uint32_t>(padded / 4u)};
            std::memcpy(command.words.data(), batch.data() + at, padded);
            commands.push_back(std::move(command));
            at += padded;
        }
        return commands;
    }

    // "59(11223344 00005566) 8()": command id and its argument words in hex.
    inline std::string describeSoundBatch(const std::vector<SoundBatchCommand> &commands)
    {
        std::string text;
        for (const SoundBatchCommand &command : commands)
        {
            text += (text.empty() ? "" : " ") + std::to_string(command.id) + "(";
            for (size_t i = 0u; i < command.words.size(); ++i)
            {
                char word[12];
                std::snprintf(word, sizeof(word), i == 0u ? "%08X" : " %08X", command.words[i]);
                text += word;
            }
            text += ")";
        }
        return text;
    }

    // Picks the batches worth a log line: the ones carrying a command seen
    // at most kFirstSightings times. The per-frame polling stays out.
    class SoundBatchNovelty
    {
    public:
        static constexpr uint32_t kFirstSightings = 8u;

        bool note(const std::vector<SoundBatchCommand> &commands)
        {
            bool news = false;
            for (const SoundBatchCommand &command : commands)
                news = ++m_seen[command.id] <= kFirstSightings || news;
            return news;
        }

        // " sub25=1 sub74=10": how often each command came in a batch.
        std::string totals() const
        {
            std::string text;
            for (const auto &[id, count] : m_seen)
                text += " sub" + std::to_string(id) + "=" + std::to_string(count);
            return text;
        }

    private:
        std::map<uint32_t, uint64_t> m_seen;
    };
}
