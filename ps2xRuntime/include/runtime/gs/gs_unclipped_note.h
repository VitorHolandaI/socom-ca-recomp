#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

// PS2X_VU1_GPU_CLIP: the VU1 skips the guest clipper and prefixes the PATH1
// packet with a GIF tag of NOP registers describing each vertex before FTOI.
// A GS that does not know the note just ignores the NOPs.
namespace gsunclipped
{
    constexpr uint32_t kNoteMagic = 0x50494C43u; // "CLIP"
    constexpr uint32_t kTriangleVertices = 3u;
    constexpr uint32_t kQwordBytes = 16u;
    constexpr uint32_t kClipPlanes = 5u; // near plus the four through the eye
    constexpr uint8_t kNopRegister = 0x0Fu;

    using PlaneDistances = std::array<float, kClipPlanes>;

    struct NoteVertex
    {
        float x, y, z; // GS pixels (XYOFFSET included) and depth, in float
        // Signed distance to each plane of the guest clipper; negative is cut
        // away. A plane the batch has off reads 1.
        PlaneDistances planeDistance;
    };
    static_assert(sizeof(NoteVertex) == 2u * kQwordBytes, "a note vertex is two qwords");
    using TriangleNote = std::array<NoteVertex, kTriangleVertices>;

    constexpr uint32_t kNoteQwords = kTriangleVertices * 2u;
    constexpr uint32_t kNoteBytes = (1u + kNoteQwords) * kQwordBytes;

    // Writes kNoteBytes: a PACKED tag (NLOOP=6, EOP=0, one NOP register, the
    // magic where REGS 8-15 would be) and two qwords per vertex. The packet it
    // describes must follow in the same buffer.
    inline void writeNote(const TriangleNote &note, uint8_t *out)
    {
        const uint32_t tag[4] = {kNoteQwords, 1u << 28, kNopRegister, kNoteMagic};
        std::memcpy(out, tag, sizeof(tag));
        std::memcpy(out + kQwordBytes, note.data(), sizeof(TriangleNote));
    }

    inline bool isNoteTag(uint64_t tagLo, uint64_t tagHi)
    {
        const bool oneNopRegister = ((tagLo >> 60) & 0xFu) == 1u && (tagHi & 0xFu) == kNopRegister;
        return oneNopRegister && static_cast<uint32_t>(tagHi >> 32) == kNoteMagic;
    }

    // `qwords` holds the data that followed a note tag, as it came.
    inline NoteVertex readNoteVertex(const uint8_t *qwords, uint32_t vertex)
    {
        NoteVertex read{};
        std::memcpy(&read, qwords + vertex * sizeof(NoteVertex), sizeof(read));
        return read;
    }

    inline bool insideEveryPlane(const PlaneDistances &distances)
    {
        for (const float distance : distances)
            if (!(distance >= 0.0f))
                return false;
        return true;
    }

    // Some plane has the three vertices on its outer side: nothing of the
    // triangle is left, whatever the other planes do.
    inline bool outsideOnePlane(const PlaneDistances &a, const PlaneDistances &b, const PlaneDistances &c)
    {
        for (uint32_t plane = 0u; plane < kClipPlanes; ++plane)
            if (a[plane] < 0.0f && b[plane] < 0.0f && c[plane] < 0.0f)
                return true;
        return false;
    }

    // True when XYZF2 holds the vertex without wrapping: 12.4 x/y, 24-bit z,
    // in front of the camera. Such a vertex keeps the packet's own values.
    inline bool fitsFixedPoint(const NoteVertex &vertex, float q)
    {
        const auto inside = [](float value, float limit) { return value >= 0.0f && value < limit; };
        return q > 0.0f && std::isfinite(q) && inside(vertex.x, 4096.0f) &&
               inside(vertex.y, 4096.0f) && inside(vertex.z, 16777216.0f);
    }
}
