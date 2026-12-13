#include "iop_compat_test_support.h"

#include "emulator/services/iop_snd_batch.h"

#include <cstring>
#include <stdexcept>

namespace
{
    using namespace iop_test;
    using namespace ps2x::iop::detail;

    void append16(std::vector<uint8_t> &bytes, uint16_t value)
    {
        bytes.push_back(static_cast<uint8_t>(value));
        bytes.push_back(static_cast<uint8_t>(value >> 8u));
    }

    void append32(std::vector<uint8_t> &bytes, uint32_t value)
    {
        append16(bytes, static_cast<uint16_t>(value));
        append16(bytes, static_cast<uint16_t>(value >> 16u));
    }

    void batchIsSplitIntoCommands()
    {
        std::vector<uint8_t> batch;
        append32(batch, 2u);
        append16(batch, 59u);
        append16(batch, 6u); // 6 bytes of arguments occupy 8
        append32(batch, 0x11223344u);
        append32(batch, 0x00005566u);
        append16(batch, 8u);
        append16(batch, 0u);

        const std::vector<SoundBatchCommand> commands = parseSoundBatch(batch);
        require(commands.size() == 2u, "two commands in the batch");
        require(commands[0].id == 59u && commands[0].words.size() == 2u, "arguments are padded to words");
        require(commands[0].words[0] == 0x11223344u, "first argument word");
        require(commands[1].id == 8u && commands[1].words.empty(), "a command without arguments");
        require(describeSoundBatch(commands) == "59(11223344 00005566) 8()", "one token per command");
    }

    void truncatedBatchNamesTheOffset()
    {
        std::vector<uint8_t> batch;
        append32(batch, 1u);
        append16(batch, 42u);
        append16(batch, 16u);
        append32(batch, 0u);
        bool threw = false;
        try
        {
            (void)parseSoundBatch(batch);
        }
        catch (const std::runtime_error &error)
        {
            threw = std::strstr(error.what(), "cmd=42") != nullptr;
        }
        require(threw, "a batch cut short must name the command that does not fit");
    }

    void repeatedCommandsStopBeingNews()
    {
        SoundBatchNovelty novelty;
        const std::vector<SoundBatchCommand> poll{{74u, {}}};
        for (uint32_t i = 0u; i < SoundBatchNovelty::kFirstSightings; ++i)
            require(novelty.note(poll), "the first sightings of a command are logged");
        require(!novelty.note(poll), "after that the polling batch is silent");
        require(novelty.note({{74u, {}}, {25u, {1u}}}), "a batch with a new command is logged again");
        require(novelty.totals() == " sub25=1 sub74=10", "totals count every command seen");
    }
}

int main()
{
    const Test tests[] = {
        {"989snd command batch is split into commands", batchIsSplitIntoCommands},
        {"a truncated batch is reported with its command", truncatedBatchNamesTheOffset},
        {"only batches with rarely seen commands are news", repeatedCommandsStopBeingNews},
    };
    return run(tests);
}
