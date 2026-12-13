#pragma once

#include "runtime/gs/gs_unclipped_note.h"
#include "runtime/ps2_vu1.h"

#include <cstdint>

// PS2X_VU1_GPU_CLIP for the SOCOM CA microprogram 0c72f450579ee02c: its
// Sutherland-Hodgman clipper is skipped and the GPU clips the triangle.
namespace vu1clip
{
    // VU1Interpreter::compiledCodeHash() of that blob (FNV-1a of the 16 KB).
    constexpr uint64_t kMicroprogramHash = 0x982A4A9D7F7D06D6ull;
    constexpr uint32_t kClipperEntryPc = 0x3770u;
    // The two-vertex clipper. It stays exact; what it kicks gets no note.
    constexpr uint32_t kSegmentClipperEntryPc = 0x35F8u;
    constexpr uint32_t kFirstBufferQword = 40u;
    constexpr uint32_t kSecondBufferQword = 76u;
    constexpr uint32_t kPlaneMaskQword = 27u;
    // XGKICK address of the packet the clipped paths build (GIF tag first).
    constexpr uint32_t kClippedPacketQword = 112u;
    // Where command 12 leaves the transformed polygon: STQ, colour and XYZ
    // qwords per vertex, the XYZ still in float.
    constexpr uint32_t kTransformedQword = 150u;
    constexpr uint32_t kTransformedVertexQwords = 3u;

    // Leaves the VU1 as the clipper does when no plane is enabled: the three
    // vertices copied to the first buffer, count in vi10, return through vi15.
    // False (state untouched) when the buffer does not fit in `dataSize`.
    bool passTriangleThrough(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    // Leaves the VU1 as the clipper does when a plane empties the polygon: no
    // vertex in vi10, which makes the three callers skip the kick.
    // False (state untouched) when the buffer does not fit in `dataSize`.
    bool dropTriangle(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    // One plane of the clipper: its bit in the mask at kPlaneMaskQword and the
    // qwords of a point on it and of its normal. In the order the clipper runs.
    struct ClipPlane
    {
        uint32_t maskBit;
        uint32_t pointQword;
        uint32_t normalQword;
    };
    constexpr ClipPlane kGuestClipPlanes[gsunclipped::kClipPlanes] = {
        {32u, 31u, 32u}, // near
        {2u, 30u, 33u},  // these four share a point: the eye
        {1u, 30u, 34u},
        {8u, 30u, 35u},
        {4u, 30u, 36u},
    };

    using TrianglePlaneDistances = std::array<gsunclipped::PlaneDistances, gsunclipped::kTriangleVertices>;

    // What the clipper computes for vertices A, B, C (vf17, vf26, vf29) at its
    // entry: dot(position - point, normal) per plane, negative outside. A plane
    // the batch has off reads 1.
    TrianglePlaneDistances planeDistances(const VU1State &state, const uint8_t *vuData, uint32_t dataSize);

    // Fills x, y, z of the triangle about to be kicked from the transformed
    // buffer. False when the packet at kClippedPacketQword is not a
    // three-vertex one.
    bool readTransformedTriangle(const uint8_t *vuData, uint32_t dataSize, gsunclipped::TriangleNote &note);
}
