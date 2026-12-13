#include "ps2_vu1_native_loops.h"
#include "ps2_vu1_native_math.h"

#include <algorithm>
#include <iterator>

namespace
{
    using namespace vu1native::math;
    using vu1native::StreamCommand;
    using vu1native::VertexSource;
    namespace loops = vu1native::loops;

    constexpr uint32_t kIntensityQword = 27u;
    constexpr int32_t kClippedOutput = 150, kPairInput = 40, kListedOutput = 41;
    constexpr int32_t kCountMask = 32767, kKickQword = 423;

    int32_t listedCount(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        auto *data = const_cast<uint8_t *>(vuData);
        return loadInteger(qword(data, dataSize, state.vi[1] + 1), 0u);
    }

    int32_t streamCount(VertexSource source, const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (source == VertexSource::Clipped)
            return state.vi[10];
        if (source == VertexSource::Pair)
            return 2;
        return listedCount(state, vuData, dataSize) & kCountMask;
    }

    // Commands 28, 30 and 32 load the batch intensity before joining command 26.
    void lightStream(VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        load(state.vf[31], qword(vuData, dataSize, kIntensityQword), kXYZW);
        loops::light(state, vuData, dataSize);
    }

    constexpr StreamCommand kStreams[] = {
        {0x0A90u, VertexSource::Clipped, loops::transformCycles, loops::transform, 4, kKickQword},
        {0x0AC8u, VertexSource::Pair, loops::transformCycles, loops::transform, 1, -1},
        {0x0AE8u, VertexSource::Listed, loops::transformCycles, loops::transform, 6, kKickQword},
        {0x0CA8u, VertexSource::Clipped, loops::fogCycles, loops::fog, 1, -1},
        {0x0CC8u, VertexSource::Pair, loops::fogCycles, loops::fog, 1, -1},
        {0x0CE8u, VertexSource::Listed, loops::fogCycles, loops::fog, 3, -1},
        {0x1110u, VertexSource::Clipped, loops::lightCycles, lightStream, 1, -1},
        {0x1138u, VertexSource::Pair, loops::lightCycles, lightStream, 1, -1},
        {0x1160u, VertexSource::Listed, loops::lightCycles, lightStream, 3, -1},
        {0x1278u, VertexSource::Clipped, loops::clampCycles, loops::clampStream, 1, -1},
    };

    // The integer registers each command's setup pairs leave behind.
    void pointAt(const StreamCommand &command, VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        if (command.kickQword >= 0 && command.source == VertexSource::Listed)
            state.vi[6] = command.kickQword;
        if (command.source == VertexSource::Clipped)
        {
            state.vi[3] = state.vi[8];
            state.vi[4] = kClippedOutput;
            state.vi[9] = state.vi[10];
        }
        else if (command.source == VertexSource::Pair)
        {
            state.vi[3] = kPairInput;
            state.vi[4] = kClippedOutput;
            state.vi[9] = 2;
        }
        else
        {
            state.vi[10] = listedCount(state, vuData, dataSize);
            state.vi[3] = static_cast<int16_t>(state.vi[1] + 2);
            state.vi[4] = kListedOutput;
            state.vi[11] = kCountMask;
            state.vi[9] = state.vi[10] & kCountMask;
        }
    }
}

namespace vu1native
{
    const StreamCommand *findStreamCommand(uint32_t pc)
    {
        const StreamCommand *found = std::find_if(std::begin(kStreams), std::end(kStreams),
                                                  [pc](const StreamCommand &c) { return c.pc == pc; });
        return found == std::end(kStreams) ? nullptr : found;
    }

    std::optional<uint32_t> streamCycles(const StreamCommand &command, const VU1State &state,
                                         const uint8_t *vuData, uint32_t dataSize)
    {
        if (vuData == nullptr || dataSize < kQwordBytes)
            return std::nullopt;
        const auto pairs = command.cycles(state, vuData, dataSize,
                                          streamCount(command.source, state, vuData, dataSize));
        return pairs ? std::optional<uint32_t>(*pairs + static_cast<uint32_t>(command.extraPairs))
                     : std::nullopt;
    }

    void runStream(const StreamCommand &command, VU1State &state, uint8_t *vuData, uint32_t dataSize)
    {
        pointAt(command, state, vuData, dataSize);
        command.loop(state, vuData, dataSize);
    }
}
