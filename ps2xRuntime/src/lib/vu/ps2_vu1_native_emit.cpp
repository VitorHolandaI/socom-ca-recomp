#include "runtime/ps2_vu1_native.h"

#include "ps2_vu1_native_math.h"

namespace
{
    using namespace vu1native::math;

    constexpr uint32_t kColourScaleQword = 327u;
    constexpr uint32_t kBufferQword = 329u;      // .x and .y: the two packet buffers
    constexpr uint32_t kClipFlagQword = 39u;     // .w
    constexpr int32_t kFirstTagQword = 290, kSecondTagQword = 300;
    constexpr int32_t kSharedTagQword = 26; // command 62 takes the tag from here
    constexpr uint32_t kPacketQwords = 10u;      // tag, then 3 vertices of 3
    constexpr uint32_t kFixedPairs = 24u, kPairsPerTriangle = 60u;
    constexpr int32_t kMaxTriangles = 128;
    // Bits 26..31 of the tag word 1: FLG 0 (PACKED) and NREG 3.
    constexpr uint32_t kPackedThreeRegisters = 3u << 2;
    constexpr uint32_t kVertexRegisters[3] = {17u, 26u, 29u}; // STQ; +1 colour, +2 XYZ

    // Command 38 copies the three transformed vertices into the free buffer.
    void emitOne(VU1State &state, uint8_t *vuData, uint32_t dataSize, vu1native::PacketKicker &kicker)
    {
        const int32_t index[3] = {state.vi[5], state.vi[6], state.vi[7]};
        for (uint32_t corner = 1u; corner < 3u; ++corner)
            load(state.vf[kVertexRegisters[corner] + 1u], qword(vuData, dataSize, 41 + index[corner]), kXYZW);
        float rawColour[4];
        for (uint32_t corner = 0u; corner < 3u; ++corner)
        {
            const uint32_t stq = kVertexRegisters[corner];
            load(state.vf[stq + 2u], qword(vuData, dataSize, 42 + index[corner]), kXYZW);
            std::memcpy(rawColour, state.vf[stq + 1u], sizeof(rawColour));
            _mm_storeu_ps(state.vf[stq + 1u],
                          product(state.vf[stq + 1u], vu1lanes::loadNormalized(state.vf[20])));
        }
        // The last FMAC of the command is the third colour product.
        double exact[4];
        for (uint32_t lane = 0u; lane < 4u; ++lane)
            exact[lane] = static_cast<double>(_mm_cvtss_f32(vu1lanes::splatNormalized(rawColour[lane]))) *
                          static_cast<double>(_mm_cvtss_f32(vu1lanes::splatNormalized(state.vf[20][lane])));
        setFlags(state, exact, kXYZW);
        for (uint32_t corner = 0u; corner < 3u; ++corner)
            load(state.vf[kVertexRegisters[corner]], qword(vuData, dataSize, 40 + index[corner]), kXYZW);
        const int32_t free = state.vi[8];
        state.vi[8] = state.vi[2];
        state.vi[11] = state.vi[2];
        state.vi[2] = free;
        for (uint32_t corner = 0u; corner < 3u; ++corner)
        {
            const uint32_t stq = kVertexRegisters[corner];
            toFixed(state.vf[stq + 1u], 1.0f);
            toFixed(state.vf[stq + 2u], 16.0f);
            for (uint32_t part = 0u; part < 3u; ++part)
                std::memcpy(qword(vuData, dataSize, free + 1 + static_cast<int32_t>(corner * 3u + part)),
                            state.vf[stq + part], kQwordBytes);
        }
        kicker.kick(static_cast<uint32_t>(static_cast<uint16_t>(free)), kPacketQwords * kQwordBytes);
    }

    // Writes the packet tag into both buffers and loads the loop constants.
    void prepareEmit(VU1State &state, uint8_t *vuData, uint32_t dataSize, int32_t tagQword)
    {
        const int32_t top = state.vi[1];
        load(state.vf[19], qword(vuData, dataSize, tagQword), kXYZW);
        vu1lanes::storeLanes(state.acc, sum(state.vf[0], vu1lanes::splatNormalized(state.vf[20][3])), kXYZ);
        state.vi[4] = static_cast<int16_t>(loadInteger(qword(vuData, dataSize, top + 2), 0u) + top);
        state.acc[3] = state.vf[0][3] - state.vf[0][3];
        for (const int32_t buffer : {kFirstTagQword, kSecondTagQword})
        {
            std::memcpy(qword(vuData, dataSize, buffer), state.vf[19], kQwordBytes);
            storeInteger(qword(vuData, dataSize, buffer), 0u, 32767 + 4); // NLOOP 3, EOP
        }
        state.vi[13] = loadInteger(qword(vuData, dataSize, top + 2), 3u);
        load(state.vf[20], qword(vuData, dataSize, kColourScaleQword), kXYZW);
        state.vi[2] = loadInteger(qword(vuData, dataSize, kBufferQword), 0u);
        state.vi[8] = loadInteger(qword(vuData, dataSize, kBufferQword), 1u);
    }

    void emitListEntry(VU1State &state, uint8_t *vuData, uint32_t dataSize, vu1native::PacketKicker &kicker)
    {
        const uint8_t *entry = qword(vuData, dataSize, state.vi[4]);
        state.vi[12] = loadInteger(entry, 3u);
        state.vi[11] = 1;
        state.vi[5] = loadInteger(entry, 0u);
        state.vi[6] = loadInteger(entry, 1u);
        state.vi[3] = static_cast<int16_t>(state.vi[12] & 1);
        state.vi[9] = loadInteger(qword(vuData, dataSize, kClipFlagQword), 3u);
        const bool frontFacing = state.vi[3] != 0;
        state.vi[7] = loadInteger(entry, 2u);
        if (!frontFacing)
            return;
        // The guest branches on vi3 right after rewriting it twice, so it sees
        // the first test again and never skips here.
        state.vi[11] = 2;
        state.vi[3] = static_cast<int16_t>((state.vi[12] & 2) | state.vi[9]);
        load(state.vf[18], qword(vuData, dataSize, 41 + state.vi[5]), kXYZW);
        emitOne(state, vuData, dataSize, kicker);
    }
}

namespace
{
    std::optional<uint32_t> emitCyclesFor(const VU1State &state, const uint8_t *vuData, uint32_t dataSize,
                                          int32_t tagQword)
    {
        if (vuData == nullptr || dataSize < (kBufferQword + 1u) * kQwordBytes)
            return std::nullopt;
        auto *data = const_cast<uint8_t *>(vuData);
        const int32_t triangles = loadInteger(qword(data, dataSize, state.vi[1] + 2), 3u);
        uint32_t tagHigh = 0u;
        std::memcpy(&tagHigh, qword(data, dataSize, tagQword) + 4u, sizeof(tagHigh));
        // PACKED with three registers: the only packet size built here.
        if (triangles < 1 || triangles > kMaxTriangles || (tagHigh >> 26) != kPackedThreeRegisters)
            return std::nullopt;
        for (uint32_t lane = 0u; lane < 2u; ++lane)
        {
            const int32_t buffer = loadInteger(qword(data, dataSize, kBufferQword), lane);
            if (buffer != kFirstTagQword && buffer != kSecondTagQword)
                return std::nullopt;
        }
        return kFixedPairs + kPairsPerTriangle * static_cast<uint32_t>(triangles);
    }

    void emitFrom(VU1State &state, uint8_t *vuData, uint32_t dataSize, int32_t tagQword,
                  vu1native::PacketKicker &kicker)
    {
        const vu1native::math::FlushingDenormals flush;
        prepareEmit(state, vuData, dataSize, tagQword);
        // Without a visible triangle the last FMAC is ACC.w = 1 - 1.
        const double zeroW[4] = {0.0, 0.0, 0.0, 0.0};
        setFlags(state, zeroW, kW);
        do
        {
            emitListEntry(state, vuData, dataSize, kicker);
            state.vi[13] = static_cast<int16_t>(state.vi[13] - 1);
            state.vi[4] = static_cast<int16_t>(state.vi[4] + 2);
        } while (state.vi[13] > 0);
        storeInteger(qword(vuData, dataSize, kBufferQword), 0u, state.vi[2]);
        storeInteger(qword(vuData, dataSize, kBufferQword), 1u, state.vi[8]);
    }
}

namespace vu1native
{
    std::optional<uint32_t> emitCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        return emitCyclesFor(state, vuData, dataSize, state.vi[1] + 1);
    }

    void emitTriangles(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker)
    {
        emitFrom(state, vuData, dataSize, state.vi[1] + 1, kicker);
    }

    std::optional<uint32_t> retaggedEmitCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize)
    {
        const auto pairs = emitCyclesFor(state, vuData, dataSize, kSharedTagQword);
        return pairs ? std::optional<uint32_t>(*pairs + 1u) : std::nullopt; // one more setup pair
    }

    void emitRetagged(VU1State &state, uint8_t *vuData, uint32_t dataSize, PacketKicker &kicker)
    {
        emitFrom(state, vuData, dataSize, kSharedTagQword, kicker);
    }
}
