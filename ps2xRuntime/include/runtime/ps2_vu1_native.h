#pragma once

#include "runtime/ps2_vu1.h"

#include <cstdint>
#include <optional>

// PS2X_VU1_NATIVE for the SOCOM CA microprogram 0c72f450579ee02c: vertex
// commands as plain C++, without pair by pair emulation.
namespace vu1native
{
    constexpr uint32_t kDispatcherPc = 0x1758u;
    constexpr uint32_t kTransformEntryPc = 0x0970u; // command 10
    constexpr uint32_t kEmitEntryPc = 0x13D0u;      // command 38
    constexpr uint32_t kCullEntryPc = 0x1290u;      // command 8
    constexpr uint32_t kFogEntryPc = 0x0B30u;       // command 18
    constexpr uint32_t kClampEntryPc = 0x1198u;     // command 122
    constexpr uint32_t kLightEntryPc = 0x0F90u;     // command 26
    constexpr uint32_t kOffsetUnpackEntryPc = 0x06F0u; // command 94
    constexpr uint32_t kScaleUnpackEntryPc = 0x0830u;  // command 96
    constexpr uint32_t kNormalEntryPc = 0x30D0u;       // command 92
    constexpr uint32_t kDetailEntryPc = 0x2B48u;       // command 58, then 38
    constexpr uint32_t kScrollEntryPc = 0x2228u;       // command 46, then 38
    // Command 10 writes STQ, colour and XYZ per vertex from here.
    constexpr uint32_t kOutputQword = 40u;
    constexpr uint32_t kMaxVertices = 83u;

    // Commands that only point a loop above at another vertex stream.
    constexpr uint32_t kRetaggedEmitEntryPc = 0x13C0u; // command 62, then 38
    inline bool isStreamEntry(uint32_t pc)
    {
        switch (pc)
        {
        case 0x0A90u: case 0x0AC8u: case 0x0AE8u: // 12 14 16
        case 0x0CA8u: case 0x0CC8u: case 0x0CE8u: // 20 22 24
        case 0x1110u: case 0x1138u: case 0x1160u: // 28 30 32
        case 0x1278u:                             // 124
            return true;
        default:
            return false;
        }
    }

    inline bool isNativeEntry(uint32_t pc)
    {
        return pc == kTransformEntryPc || pc == kEmitEntryPc || pc == kCullEntryPc ||
               pc == kFogEntryPc || pc == kClampEntryPc || pc == kLightEntryPc ||
               pc == kOffsetUnpackEntryPc || pc == kScaleUnpackEntryPc || pc == kNormalEntryPc || pc == kDetailEntryPc ||
               pc == kScrollEntryPc || pc == kRetaggedEmitEntryPc || isStreamEntry(pc);
    }

    inline bool isGpuBatchSafePc(uint32_t pc)
    {
        return pc == kTransformEntryPc || pc == kFogEntryPc || pc == kLightEntryPc ||
               pc == kClampEntryPc || pc == kEmitEntryPc ||
               pc == kDetailEntryPc || pc == kScrollEntryPc || pc == kRetaggedEmitEntryPc ||
               (pc >= 0x1748u && pc < 0x1F98u) ||
               // commands 98 and 100: each stores qword 39.w, which the vertex
               // math never reads.
               (pc >= 0x20E8u && pc <= 0x20F8u) || (pc >= 0x2100u && pc <= 0x2118u);
    }

    // Each command has a *Cycles that says how long the guest routine would
    // take, or nullopt when the batch must stay on the compiled path. The
    // command itself runs only after that and leaves memory, registers, MAC
    // and current status bits as the guest routine does.
    std::optional<uint32_t> transformCycles(const VU1State &state, const uint8_t *vuData,
                                            uint32_t dataSize);
    void transformVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    // PATH1 as commands 38, 46 and 58 see it: one whole packet at a quadword address.
    class PacketKicker
    {
    public:
        virtual ~PacketKicker() = default;
        virtual void kick(uint32_t qword, uint32_t bytes) = 0;
    };

    std::optional<uint32_t> emitCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void emitTriangles(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker);

    std::optional<uint32_t> cullCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void cullBackFaces(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    std::optional<uint32_t> fogCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void fogVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    std::optional<uint32_t> clampCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void clampColours(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    std::optional<uint32_t> lightCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void lightVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    // Commands 94 and 96 share the layout and differ in how positions land.
    std::optional<uint32_t> unpackCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void unpackOffsetVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize);
    void unpackScaledVertices(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    std::optional<uint32_t> normalCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void computeFaceNormals(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    // Extra texture passes over the vertices command 10 left; both end by
    // jumping into command 38.
    std::optional<uint32_t> detailCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void detailPass(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker);

    std::optional<uint32_t> scrollCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void scrollPass(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker);

    // Where a command's vertices come from: the clipper's output (vi8, vi10),
    // two fixed vertices, or the header's own list.
    enum class VertexSource { Clipped, Pair, Listed };
    using StreamCycles = std::optional<uint32_t> (*)(const VU1State &, const uint8_t *, uint32_t, int32_t);
    using StreamLoop = void (*)(VU1State &, uint8_t *, uint32_t);

    struct StreamCommand
    {
        uint32_t pc;
        VertexSource source;
        StreamCycles cycles;   // of the loop, for a given vertex count
        StreamLoop loop;       // starts with vi3, vi4 and vi9 already set
        int32_t extraPairs;    // setup pairs beyond the plain command's
        int32_t kickQword;     // XGKICK before the loop, or -1
    };

    const StreamCommand *findStreamCommand(uint32_t pc);
    std::optional<uint32_t> streamCycles(const StreamCommand &command, const VU1State &state,
                                         const uint8_t *vuData, uint32_t dataSize);
    void runStream(const StreamCommand &command, VU1State &state, uint8_t *vuData, uint32_t dataSize);

    std::optional<uint32_t> retaggedEmitCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);
    void emitRetagged(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker);
}
