#include "MiniTest.h"
#include "runtime/ps2_vu1_clip_pass.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t kDataSize = 16384u;
    constexpr uint8_t kSources[12] = {17u, 18u, 19u, 26u, 27u, 28u, 29u, 30u, 31u, 17u, 18u, 19u};

    VU1State triangleAtClipperEntry()
    {
        VU1State state{};
        for (uint32_t reg = 0u; reg < 32u; ++reg)
            for (uint32_t lane = 0u; lane < 4u; ++lane)
                state.vf[reg][lane] = static_cast<float>(reg * 10u + lane) + 0.5f;
        state.vi[11] = 3;
        state.vi[15] = 0x408; // return address 0x2040
        state.pc = vu1clip::kClipperEntryPc;
        return state;
    }
}

void register_ps2_vu1_clip_pass_tests()
{
    MiniTest::Case("PS2VU1ClipPass", [](TestCase &tc)
    {
        tc.Run("triangle leaves the clipper unclipped, as with every plane off", [](TestCase &t)
        {
            std::vector<uint8_t> data(kDataSize, 0xEEu);
            const uint32_t planeMask = 0x0000002Bu;
            std::memcpy(data.data() + vu1clip::kPlaneMaskQword * 16u, &planeMask, sizeof(planeMask));
            VU1State state = triangleAtClipperEntry();

            t.IsTrue(vu1clip::passTriangleThrough(state, data.data(), kDataSize), "pass-through applies");
            for (uint32_t index = 0u; index < 12u; ++index)
                t.IsTrue(std::memcmp(data.data() + (40u + index) * 16u, state.vf[kSources[index]], 16u) == 0,
                         "qword " + std::to_string(40u + index) + " holds vf" + std::to_string(kSources[index]));
            t.Equals(data[39u * 16u + 15u], static_cast<uint8_t>(0xEEu), "qword before the buffer is untouched");
            t.Equals(data[52u * 16u], static_cast<uint8_t>(0xEEu), "qword after the buffer is untouched");
            t.Equals(state.vi[4], 0x2B, "vi4 holds the plane mask");
            t.Equals(state.vi[5], 40, "vi5 is the first buffer");
            t.Equals(state.vi[6], 76, "vi6 is the second buffer");
            t.Equals(state.vi[8], 40, "vi8 points at the output polygon");
            t.Equals(state.vi[10], 3, "vi10 is the vertex count");
            t.Equals(state.pc, 0x2040u, "returns through vi15");
        });

        tc.Run("transformed triangle is read from the XYZ qword of each vertex", [](TestCase &t)
        {
            std::vector<uint8_t> data(kDataSize, 0u);
            const uint32_t tag = 3u | 0x8000u;
            std::memcpy(data.data() + vu1clip::kClippedPacketQword * 16u, &tag, sizeof(tag));
            for (uint32_t vertex = 0u; vertex < 3u; ++vertex)
            {
                const float xyzw[4] = {100.5f + vertex, -200.25f - vertex, 3.0e7f * (vertex + 1u), 254.0f};
                std::memcpy(data.data() + (150u + vertex * 3u + 2u) * 16u, xyzw, sizeof(xyzw));
            }
            gsunclipped::TriangleNote note{};
            note[1].planeDistance[0] = 7.0f;
            t.IsTrue(vu1clip::readTransformedTriangle(data.data(), kDataSize, note), "triangle is read");
            t.Equals(note[0].x, 100.5f, "vertex 0 x");
            t.Equals(note[1].y, -201.25f, "vertex 1 y");
            t.Equals(note[2].z, 9.0e7f, "vertex 2 z");
            t.Equals(note[1].planeDistance[0], 7.0f, "plane distances are left alone");

            const uint32_t fanTag = 5u | 0x8000u;
            std::memcpy(data.data() + vu1clip::kClippedPacketQword * 16u, &fanTag, sizeof(fanTag));
            t.IsFalse(vu1clip::readTransformedTriangle(data.data(), kDataSize, note),
                      "a five-vertex packet is the guest clipper's, not a pass-through");
            t.IsFalse(vu1clip::readTransformedTriangle(data.data(), 158u * 16u, note),
                      "a data block ending before qword 159 is refused");
        });

        tc.Run("plane distances are the clipper's dot product, and 1 with the plane off", [](TestCase &t)
        {
            std::vector<uint8_t> data(kDataSize, 0u);
            const float nearPoint[4] = {1.0f, 2.0f, 3.0f, 0.0f};
            const float nearNormal[4] = {0.0f, 0.0f, -2.0f, 0.0f};
            const float eye[4] = {10.0f, 0.0f, 0.0f, 0.0f};
            const float thirdNormal[4] = {1.0f, 0.5f, 0.0f, 0.0f};
            std::memcpy(data.data() + 31u * 16u, nearPoint, sizeof(nearPoint));
            std::memcpy(data.data() + 32u * 16u, nearNormal, sizeof(nearNormal));
            std::memcpy(data.data() + 30u * 16u, eye, sizeof(eye));
            std::memcpy(data.data() + 34u * 16u, thirdNormal, sizeof(thirdNormal));
            VU1State state{};
            state.vf[17][2] = 3.0f;  // on the near plane
            state.vf[26][2] = -7.0f; // inside it
            state.vf[29][2] = 4.5f;  // outside it
            state.vf[29][0] = 4.0f;
            state.vf[29][1] = 8.0f;

            const vu1clip::TrianglePlaneDistances off = vu1clip::planeDistances(state, data.data(), kDataSize);
            for (const gsunclipped::PlaneDistances &vertex : off)
                for (const float distance : vertex)
                    t.Equals(distance, 1.0f, "mask clear: nothing is cut");

            const uint32_t planeMask = 0x20u | 0x01u; // near and the plane of normal 34
            std::memcpy(data.data() + vu1clip::kPlaneMaskQword * 16u, &planeMask, sizeof(planeMask));
            const vu1clip::TrianglePlaneDistances on = vu1clip::planeDistances(state, data.data(), kDataSize);
            t.Equals(on[0][0], 0.0f, "vertex A on the near plane");
            t.Equals(on[1][0], 20.0f, "vertex B inside the near plane");
            t.Equals(on[2][0], -3.0f, "vertex C outside the near plane");
            t.Equals(on[2][2], -2.0f, "vertex C against the plane through the eye: (4-10)*1 + 8*0.5");
            t.Equals(on[0][2], -10.0f, "vertex A against the plane through the eye");
            t.Equals(on[2][1], 1.0f, "a plane whose bit is clear stays at 1");
            t.Equals(on[2][3], 1.0f, "and so does the next one");
        });

        tc.Run("a dropped triangle returns as the clipper does with no vertex left", [](TestCase &t)
        {
            std::vector<uint8_t> data(kDataSize, 0xEEu);
            const uint32_t planeMask = 0x0000002Bu;
            std::memcpy(data.data() + vu1clip::kPlaneMaskQword * 16u, &planeMask, sizeof(planeMask));
            VU1State state = triangleAtClipperEntry();

            t.IsTrue(vu1clip::dropTriangle(state, data.data(), kDataSize), "the drop applies");
            t.Equals(state.vi[10], 0, "vi10: no vertex, the callers skip the kick on it");
            t.Equals(state.vi[11], 0, "vi11: the plane that emptied the polygon emitted nothing");
            t.Equals(state.vi[8], 76, "vi8 is the buffer that plane wrote to");
            t.Equals(state.vi[4], 0x2B, "vi4 holds the plane mask");
            t.Equals(state.pc, 0x2040u, "returns through vi15");
            t.IsTrue(std::memcmp(data.data() + 40u * 16u, state.vf[17], 16u) == 0,
                     "the prologue copy to the first buffer still happens");

            std::vector<uint8_t> small(51u * 16u, 0xEEu);
            VU1State untouched = triangleAtClipperEntry();
            t.IsFalse(vu1clip::dropTriangle(untouched, small.data(), static_cast<uint32_t>(small.size())),
                      "a data block too small is refused");
            t.Equals(untouched.pc, vu1clip::kClipperEntryPc, "and the state stays at the clipper entry");
        });

        tc.Run("a data block too small for the buffer is refused untouched", [](TestCase &t)
        {
            std::vector<uint8_t> data(51u * 16u, 0xEEu);
            VU1State state = triangleAtClipperEntry();
            t.IsFalse(vu1clip::passTriangleThrough(state, data.data(), static_cast<uint32_t>(data.size())),
                      "buffer end at qword 52 does not fit");
            t.Equals(state.pc, vu1clip::kClipperEntryPc, "pc stays at the clipper entry");
            t.Equals(state.vi[10], 0, "vi10 is not written");
            t.Equals(data[40u * 16u], static_cast<uint8_t>(0xEEu), "memory is not written");
        });
    });
}
