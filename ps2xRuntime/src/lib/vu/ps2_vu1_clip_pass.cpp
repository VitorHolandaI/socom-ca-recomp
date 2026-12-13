#include "runtime/ps2_vu1_clip_pass.h"

#include "runtime/ps2_memory.h"

#include <array>
#include <cstring>

namespace
{
    // Vertex A, B, C (position, ST, colour each) and A again to close the loop.
    constexpr uint8_t kVertexRegisters[12] = {17u, 18u, 19u, 26u, 27u, 28u, 29u, 30u, 31u, 17u, 18u, 19u};
    constexpr uint32_t kQwordBytes = 16u;
}

bool vu1clip::passTriangleThrough(VU1State &state, uint8_t *vuData, uint32_t dataSize)
{
    const uint32_t bufferEnd =
        (kFirstBufferQword + static_cast<uint32_t>(sizeof(kVertexRegisters))) * kQwordBytes;
    if (vuData == nullptr || bufferEnd > dataSize)
        return false;

    for (uint32_t index = 0u; index < sizeof(kVertexRegisters); ++index)
        std::memcpy(vuData + (kFirstBufferQword + index) * kQwordBytes,
                    state.vf[kVertexRegisters[index]], kQwordBytes);

    uint32_t planeMask = 0u;
    std::memcpy(&planeMask, vuData + kPlaneMaskQword * kQwordBytes, sizeof(planeMask));
    state.vi[4] = static_cast<int16_t>(planeMask & 0xFFFFu);
    state.vi[5] = static_cast<int32_t>(kFirstBufferQword);
    state.vi[6] = static_cast<int32_t>(kSecondBufferQword);
    state.vi[8] = static_cast<int32_t>(kFirstBufferQword);
    state.vi[10] = state.vi[11];
    state.pc = (static_cast<uint32_t>(state.vi[15]) & 0x7FFu) * 8u;
    return true;
}

bool vu1clip::dropTriangle(VU1State &state, uint8_t *vuData, uint32_t dataSize)
{
    if (!passTriangleThrough(state, vuData, dataSize))
        return false;
    state.vi[8] = static_cast<int32_t>(kSecondBufferQword);
    state.vi[10] = 0;
    state.vi[11] = 0;
    return true;
}

vu1clip::TrianglePlaneDistances vu1clip::planeDistances(const VU1State &state, const uint8_t *vuData,
                                                        uint32_t dataSize)
{
    TrianglePlaneDistances distances;
    for (gsunclipped::PlaneDistances &vertex : distances)
        vertex.fill(1.0f);
    constexpr uint32_t kLastPlaneQword = 36u;
    if (vuData == nullptr || (kLastPlaneQword + 1u) * kQwordBytes > dataSize)
        return distances;
    uint32_t planeMask = 0u;
    std::memcpy(&planeMask, vuData + kPlaneMaskQword * kQwordBytes, sizeof(planeMask));
    constexpr uint8_t kPositionRegisters[3] = {17u, 26u, 29u};
    for (uint32_t plane = 0u; plane < gsunclipped::kClipPlanes; ++plane)
    {
        if ((planeMask & kGuestClipPlanes[plane].maskBit) == 0u)
            continue;
        float point[3], normal[3];
        std::memcpy(point, vuData + kGuestClipPlanes[plane].pointQword * kQwordBytes, sizeof(point));
        std::memcpy(normal, vuData + kGuestClipPlanes[plane].normalQword * kQwordBytes, sizeof(normal));
        for (uint32_t vertex = 0u; vertex < distances.size(); ++vertex)
        {
            const float *position = state.vf[kPositionRegisters[vertex]];
            distances[vertex][plane] = (position[0] - point[0]) * normal[0] +
                                       (position[1] - point[1]) * normal[1] +
                                       (position[2] - point[2]) * normal[2];
        }
    }
    return distances;
}

bool vu1clip::readTransformedTriangle(const uint8_t *vuData, uint32_t dataSize, gsunclipped::TriangleNote &note)
{
    const uint32_t triangleEnd =
        (kTransformedQword + gsunclipped::kTriangleVertices * kTransformedVertexQwords) * kQwordBytes;
    if (vuData == nullptr || triangleEnd > dataSize)
        return false;
    uint32_t tagWord = 0u;
    std::memcpy(&tagWord, vuData + kClippedPacketQword * kQwordBytes, sizeof(tagWord));
    if ((tagWord & 0x7FFFu) != gsunclipped::kTriangleVertices)
        return false;
    for (uint32_t vertex = 0u; vertex < gsunclipped::kTriangleVertices; ++vertex)
    {
        const uint32_t xyzQword = kTransformedQword + vertex * kTransformedVertexQwords + 2u;
        std::memcpy(&note[vertex], vuData + xyzQword * kQwordBytes, 3u * sizeof(float));
    }
    return true;
}

bool VU1Interpreter::passClipperThrough(const RunContext &context)
{
    // The routine with every plane off takes about this many cycles.
    constexpr uint64_t kRoutineCycles = 64u;
    m_clipPassLive = false;
    if (m_cycle + kRoutineCycles + 4u >= context.budgetEnd)
        return false;
    // Stores and PATH1 qwords issued before the call land first, as they would.
    advanceQuietTo(m_cycle + kRoutineCycles);
    const vu1clip::TrianglePlaneDistances planes =
        vu1clip::planeDistances(m_state, context.vuData, context.dataSize);
    // The guest clipper ends with no vertex here; passing it on would cost a
    // kick per texture pass for a triangle the GPU then throws away.
    if (gsunclipped::outsideOnePlane(planes[0], planes[1], planes[2]))
        return vu1clip::dropTriangle(m_state, context.vuData, context.dataSize);
    // Kept apart from m_kickNote: the previous triangle may still be in PATH1.
    m_clipPassPlanes = planes;
    m_clipPassLive = vu1clip::passTriangleThrough(m_state, context.vuData, context.dataSize);
    return m_clipPassLive;
}

// advanceTo, minus the cycles in which no pipeline has anything to commit.
void VU1Interpreter::advanceQuietTo(uint64_t targetCycle)
{
    while (m_cycle < targetCycle && pipelinesPending())
        advanceOneCycle();
    if (m_cycle >= targetCycle)
        return;
    m_cycle = targetCycle;
    m_state.cycles = m_cycle;
}

// Read at XGKICK issue: PATH1 copies the packet over the next cycles, when
// the next triangle may already be overwriting the transformed buffer. The
// triangle stays live after the kick: the multitexture commands kick it again
// from the same buffer with other STs, once per pass.
void VU1Interpreter::noteUnclippedKick(uint32_t qwordAddress)
{
    if (qwordAddress != vu1clip::kClippedPacketQword)
        return;
    m_kickUnclipped = vu1clip::readTransformedTriangle(m_activeVuData, m_activeVuDataSize, m_kickNote);
    for (uint32_t vertex = 0u; vertex < m_clipPassPlanes.size(); ++vertex)
        m_kickNote[vertex].planeDistance = m_clipPassPlanes[vertex];
}

bool VU1Interpreter::submitUnclippedKick()
{
    std::array<uint8_t, 512> noted{};
    if (m_xgkick.totalBytes > noted.size() - gsunclipped::kNoteBytes)
        return false;
    gsunclipped::writeNote(m_kickNote, noted.data());
    std::memcpy(noted.data() + gsunclipped::kNoteBytes, m_xgkick.packet.data(), m_xgkick.totalBytes);
    m_activeMemory->submitGifPacket(GifPathId::Path1, noted.data(),
                                    gsunclipped::kNoteBytes + m_xgkick.totalBytes);
    return true;
}
