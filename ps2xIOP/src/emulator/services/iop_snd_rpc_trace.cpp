#include "iop_snd_rpc_trace.h"

#include "iop_snd_batch.h"
#include "ps2x/iop/iop_host.h"

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kSoundCommandBatch = 77u;

        SoundBatchNovelty &soundBatchNovelty()
        {
            static SoundBatchNovelty novelty;
            return novelty;
        }

        // PS2X_TRACE_SND_RPC: 989snd calls one by one, except the command
        // batches (77) after the first 40; those show as a count every 500.
        std::string soundRpcTraceLine(uint32_t function, uint32_t sendSize)
        {
            static std::map<uint32_t, uint64_t> callsByFunction;
            static uint64_t calls = 0u;
            ++callsByFunction[function];
            if (++calls <= 40u || function != kSoundCommandBatch)
                return "[sndrpc] #" + std::to_string(calls) + " fn=" + std::to_string(function) +
                       " sendSize=" + std::to_string(sendSize);
            if (calls % 500u != 0u)
                return {};
            std::string line = "[sndrpc] calls=" + std::to_string(calls);
            for (const auto &[id, count] : callsByFunction)
                line += " fn" + std::to_string(id) + "=" + std::to_string(count);
            return line + soundBatchNovelty().totals();
        }

        // The real requests (play, stream, volume) travel inside fn 77.
        void traceSoundBatch(IopHost &host, uint32_t address, uint32_t size)
        {
            std::vector<uint8_t> batch(size);
            if (size == 0u || !host.readGuest(address, batch.data(), batch.size()))
                return;
            try
            {
                const std::vector<SoundBatchCommand> commands = parseSoundBatch(batch);
                if (soundBatchNovelty().note(commands))
                    host.log(LogLevel::Info, "[sndrpc:lote] " + describeSoundBatch(commands));
            }
            catch (const std::runtime_error &error)
            {
                host.log(LogLevel::Warning, std::string("[sndrpc:lote] ") + error.what());
            }
        }
    }

    void traceSoundRpc(IopHost &host, uint32_t function, uint32_t sendAddress, uint32_t sendSize)
    {
        const std::string line = soundRpcTraceLine(function, sendSize);
        if (!line.empty())
            host.log(LogLevel::Info, line);
        if (function == kSoundCommandBatch)
            traceSoundBatch(host, sendAddress, sendSize);
    }
}
