#include "MiniTest.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_gl_scale.h"
#include "runtime/gs/gs_hd_textures.h"
#include "runtime/gs/gs_unclipped_clip_space.h"
#include "runtime/gs/gs_unclipped_note.h"
#include "runtime/ps2_memory.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>

namespace
{
    // Keeps what the frontend submits; no VRAM behind it.
    class BatchRecordingBackend : public GSRasterBackend
    {
    public:
        explicit BatchRecordingBackend(std::vector<GSPrimitiveBatch> &batches) : m_batches(batches) {}

        void Initialize(uint8_t *, uint32_t) override {}
        void Reset() override {}
        void Submit(const GSPrimitiveBatch &batch) override { m_batches.push_back(batch); }
        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
        void BeginTransfer(const GSTransferCommand &) override {}
        void UploadImage(const uint8_t *, uint32_t) override {}
        void Flush() override {}
        void TextureFlush() override {}
        void Sync(GSSyncReason) override {}
        PresentationFrame Present(const GSPresentationRequest &) override { return {}; }
        bool ClearFramebuffer(const GSContext &, uint32_t) override { return false; }
        uint32_t ConsumeLocalToHostBytes(uint8_t *, uint32_t) override { return 0u; }
        uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0u; }
        void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
        void SnapshotVram(std::vector<uint8_t> &) const override {}
        GSTransferSnapshot GetTransferSnapshot() const override { return {}; }

    private:
        std::vector<GSPrimitiveBatch> &m_batches;
    };

    struct PacketVertex
    {
        float s, t, q;
        uint16_t x, y; // 12.4
        uint32_t z;
    };

    void appendWords(std::vector<uint8_t> &out, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
    {
        const uint32_t words[4] = {w0, w1, w2, w3};
        const auto *bytes = reinterpret_cast<const uint8_t *>(words);
        out.insert(out.end(), bytes, bytes + sizeof(words));
    }

    uint32_t floatBits(float value)
    {
        uint32_t bits = 0u;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }

    // What the SOCOM clipped path kicks: PRIM triangle, STQ + RGBAQ + XYZF2.
    void appendTrianglePacket(std::vector<uint8_t> &out, const PacketVertex vertices[3])
    {
        const uint32_t pre = 1u << 14, primTriangle = 3u << 15, nreg3 = 3u << 28;
        appendWords(out, 3u | 0x8000u, pre | primTriangle | nreg3, 0x412u, 0u);
        for (uint32_t i = 0u; i < 3u; ++i)
        {
            const PacketVertex &v = vertices[i];
            appendWords(out, floatBits(v.s), floatBits(v.t), floatBits(v.q), 0u);
            appendWords(out, 0x80u, 0x80u, 0x80u, 0x80u);
            appendWords(out, v.x, v.y, v.z << 4, 0u);
        }
    }

    std::vector<uint8_t> notedPacket(const gsunclipped::TriangleNote &note, const PacketVertex vertices[3])
    {
        std::vector<uint8_t> packet(gsunclipped::kNoteBytes);
        gsunclipped::writeNote(note, packet.data());
        appendTrianglePacket(packet, vertices);
        return packet;
    }

    GSVertex screenVertex(float x, float y, double z, float q, bool unclipped)
    {
        GSVertex vertex{};
        vertex.x = x;
        vertex.y = y;
        vertex.z = z;
        vertex.q = q;
        vertex.unclipped = unclipped;
        return vertex;
    }

    void noteTests(TestCase &tc)
    {
        tc.Run("note is a PACKED tag of NOP registers followed by two qwords per vertex", [](TestCase &t)
        {
            const gsunclipped::TriangleNote note = {{{1.5f, -2.25f, 3.0f, {0.5f, 1.0f, 2.0f, 3.0f, 4.0f}},
                                                     {4.0f, 5.0f, 6.0f, {-8.0f, 1.0f, 1.0f, 1.0f, -0.25f}},
                                                     {-7e9f, 8.0f, 9.0f, {1.0f, 1.0f, 1.0f, 1.0f, 1.0f}}}};
            uint8_t bytes[gsunclipped::kNoteBytes];
            gsunclipped::writeNote(note, bytes);

            uint64_t tagLo = 0u, tagHi = 0u;
            std::memcpy(&tagLo, bytes, 8u);
            std::memcpy(&tagHi, bytes + 8u, 8u);
            t.Equals(tagLo & 0x7FFFu, static_cast<uint64_t>(6u), "NLOOP is two qwords per vertex");
            t.Equals((tagLo >> 15) & 1u, static_cast<uint64_t>(0u), "EOP is clear: the packet follows");
            t.Equals((tagLo >> 46) & 1u, static_cast<uint64_t>(0u), "PRE is clear: PRIM is left alone");
            t.Equals((tagLo >> 58) & 3u, static_cast<uint64_t>(GIF_FMT_PACKED), "PACKED");
            t.Equals((tagLo >> 60) & 0xFu, static_cast<uint64_t>(1u), "one register");
            t.Equals(tagHi & 0xFu, static_cast<uint64_t>(0xFu), "the register is NOP");
            t.IsTrue(gsunclipped::isNoteTag(tagLo, tagHi), "the tag is recognised");

            for (uint32_t vertex = 0u; vertex < 3u; ++vertex)
            {
                const gsunclipped::NoteVertex read = gsunclipped::readNoteVertex(bytes + 16u, vertex);
                t.IsTrue(std::memcmp(&read, &note[vertex], sizeof(read)) == 0,
                         "vertex survives the round trip bit for bit");
            }
            t.IsTrue(gsunclipped::insideEveryPlane(note[0].planeDistance), "vertex 0 is inside");
            t.IsFalse(gsunclipped::insideEveryPlane(note[1].planeDistance), "vertex 1 is cut by two planes");
        });

        tc.Run("a NOP tag without the magic is not a note", [](TestCase &t)
        {
            const uint64_t oneNop = 1ull << 60;
            t.IsFalse(gsunclipped::isNoteTag(oneNop | 6u, 0xFull), "plain NOP padding");
            t.IsFalse(gsunclipped::isNoteTag(oneNop | 3u, 0x50494C4300000000ull | 0xEull), "A+D with the magic");
            t.IsFalse(gsunclipped::isNoteTag((2ull << 60) | 3u, 0x50494C4300000000ull | 0xFFull), "two registers");
        });

        tc.Run("fitsFixedPoint follows the XYZF2 ranges", [](TestCase &t)
        {
            t.IsTrue(gsunclipped::fitsFixedPoint({0.0f, 0.0f, 0.0f, {}}, 0.01f), "origin");
            t.IsTrue(gsunclipped::fitsFixedPoint({4095.9f, 4095.9f, 16777215.0f, {}}, 0.01f), "upper corner");
            t.IsFalse(gsunclipped::fitsFixedPoint({4096.0f, 100.0f, 10.0f, {}}, 0.01f), "x wraps at 4096");
            t.IsFalse(gsunclipped::fitsFixedPoint({100.0f, -0.5f, 10.0f, {}}, 0.01f), "negative y");
            t.IsFalse(gsunclipped::fitsFixedPoint({100.0f, 100.0f, 16777216.0f, {}}, 0.01f), "z past 24 bits");
            t.IsFalse(gsunclipped::fitsFixedPoint({100.0f, 100.0f, 10.0f, {}}, -0.01f), "behind the camera");
            t.IsFalse(gsunclipped::fitsFixedPoint({100.0f, 100.0f, 10.0f, {}}, 0.0f), "q of zero");
            t.IsFalse(gsunclipped::fitsFixedPoint({std::nanf(""), 100.0f, 10.0f, {}}, 0.01f), "NaN position");
        });
    }

    void clipSpaceTests(TestCase &tc)
    {
        tc.Run("outsideOnePlane wants the three vertices outside the same plane", [](TestCase &t)
        {
            const gsunclipped::PlaneDistances inside{1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
            gsunclipped::PlaneDistances a = inside, b = inside, c = inside;
            t.IsFalse(gsunclipped::outsideOnePlane(a, b, c), "all inside");
            a[3] = -2.0f;
            b[3] = -0.5f;
            t.IsFalse(gsunclipped::outsideOnePlane(a, b, c), "two outside plane 3: it crosses");
            c[1] = -4.0f;
            t.IsFalse(gsunclipped::outsideOnePlane(a, b, c), "each outside, but not the same plane");
            c[3] = -1.0e-6f;
            t.IsTrue(gsunclipped::outsideOnePlane(a, b, c), "all three outside plane 3");
            c[3] = 0.0f;
            t.IsFalse(gsunclipped::outsideOnePlane(a, b, c), "a vertex on the plane is inside, as in the guest");
        });

        tc.Run("needsGpuClip refuses a q too small to give a finite w", [](TestCase &t)
        {
            std::array<GSVertex, 3> tri{};
            for (GSVertex &vertex : tri)
                vertex.q = 0.01f;
            tri[1].unclipped = true;
            t.IsTrue(gsunclipped::needsGpuClip(tri, false), "ordinary q");
            tri[2].q = 1.0e-42f;
            t.IsFalse(gsunclipped::needsGpuClip(tri, false), "denormal q: 1/q overflows a float");
            tri[2].q = -1.0e-42f;
            t.IsFalse(gsunclipped::needsGpuClip(tri, false), "and so does the negative one");
        });

        tc.Run("needsGpuClip wants one unclipped vertex and a usable q on all three", [](TestCase &t)
        {
            std::array<GSVertex, 3> tri = {screenVertex(2000.0f, 2000.0f, 100.0, 0.01f, false),
                                           screenVertex(2100.0f, 2000.0f, 100.0, 0.02f, false),
                                           screenVertex(9000.0f, 2100.0f, 100.0, -0.5f, true)};
            t.IsTrue(gsunclipped::needsGpuClip(tri, false), "one vertex behind the camera");
            t.IsFalse(gsunclipped::needsGpuClip(tri, true), "UV triangles have no q to rebuild w from");
            tri[0].q = 0.0f;
            t.IsFalse(gsunclipped::needsGpuClip(tri, false), "q of zero has no w");
            tri[0].q = 0.01f;
            tri[2].unclipped = false;
            t.IsFalse(gsunclipped::needsGpuClip(tri, false), "every vertex fits: ordinary path");
        });

        tc.Run("toClipSpace divides back to the screen position and plain s, t", [](TestCase &t)
        {
            // Power-of-two target, so the expected values are exact in float.
            const gsunclipped::ScreenToNdc map{1728.0f, 1824.0f, 2.0f / 1024.0f, 2.0f / 512.0f};
            GSVertex vertex = screenVertex(1728.0f + 256.0f, 1824.0f + 384.0f, 8388608.0, 0.25f, false);
            vertex.s = 0.5f * 0.25f;
            vertex.t = 0.75f * 0.25f;
            const gsunclipped::ClipSpaceVertex clip = gsunclipped::toClipSpace(vertex, map);
            t.Equals(clip.w, 4.0f, "w is 1 / q");
            t.Equals(clip.x / clip.w, -0.5f, "x divides back to NDC");
            t.Equals(clip.y / clip.w, 0.5f, "y divides back to NDC");
            t.Equals(clip.depth, 0.5f, "depth is z / 2^24");
            t.Equals(clip.s, 0.5f, "s without q");
            t.Equals(clip.t, 0.75f, "t without q");
        });

        tc.Run("a vertex behind the camera gets negative w and keeps its line", [](TestCase &t)
        {
            // Clip-space edge from (x=1, w=2) to (x=3, w=-2), seen through the
            // mirrored screen position the divide by a negative w produces.
            const gsunclipped::ScreenToNdc map{0.0f, 0.0f, 1.0f, 1.0f};
            const GSVertex front = screenVertex(1.0f + 1.0f / 2.0f, 1.0f, 0.0, 1.0f / 2.0f, false);
            const GSVertex behind = screenVertex(1.0f + 3.0f / -2.0f, 1.0f, 0.0, 1.0f / -2.0f, true);
            const gsunclipped::ClipSpaceVertex a = gsunclipped::toClipSpace(front, map);
            const gsunclipped::ClipSpaceVertex b = gsunclipped::toClipSpace(behind, map);
            t.Equals(a.w, 2.0f, "front w");
            t.Equals(b.w, -2.0f, "behind w");
            t.Equals(a.x, 1.0f, "front clip x");
            t.Equals(b.x, 3.0f, "behind clip x");
        });
    }

    void frontendTests(TestCase &tc)
    {
        tc.Run("frontend replaces only the vertices XYZF2 could not hold", [](TestCase &t)
        {
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GSRegisters regs{};
            std::vector<GSPrimitiveBatch> batches;
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), &regs);
            gs.setRasterBackend(std::make_unique<BatchRecordingBackend>(batches));

            const PacketVertex vertices[3] = {{0.1f, 0.2f, 0.01f, 2000u * 16u, 2100u * 16u, 5000u},
                                              {0.3f, 0.4f, 0.02f, 2200u * 16u, 2100u * 16u, 6000u},
                                              {0.5f, 0.6f, -0.5f, 0xFFFFu, 0x1234u, 0xABCDEu}};
            const gsunclipped::TriangleNote note = {{{2000.03f, 2100.02f, 5000.4f, {12.0f, 1.0f, 1.0f, 1.0f, 1.0f}},
                                                     {2200.01f, 2100.05f, 6000.7f, {3.0f, 1.0f, 1.0f, -4.0f, 1.0f}},
                                                     {-91234.5f, 70000.25f, -3.0e7f, {-9.0f, 1.0f, 1.0f, 1.0f, 1.0f}}}};
            const std::vector<uint8_t> noted = notedPacket(note, vertices);
            gs.processGIFPacket(noted.data(), static_cast<uint32_t>(noted.size()));

            t.Equals(batches.size(), static_cast<size_t>(1u), "one triangle is drawn");
            if (batches.size() != 1u)
                return;
            const auto &drawn = batches[0].vertices;
            t.IsFalse(drawn[0].unclipped, "vertex 0 fits");
            t.Equals(drawn[0].x, 2000.0f, "vertex 0 keeps the fixed-point x");
            t.Equals(drawn[0].z, 5000.0, "vertex 0 keeps the fixed-point z");
            t.Equals(drawn[0].clipDistance[0], 12.0f, "vertex 0 carries its plane distances");
            t.IsTrue(drawn[1].unclipped, "vertex 1 fits but is outside one plane");
            t.Equals(drawn[1].y, 2100.0f, "vertex 1 keeps the fixed-point y");
            t.Equals(drawn[1].clipDistance[3], -4.0f, "vertex 1 carries its plane distances");
            t.IsTrue(drawn[2].unclipped, "vertex 2 is behind the camera");
            t.Equals(drawn[2].x, -91234.5f, "vertex 2 takes the float x");
            t.Equals(drawn[2].y, 70000.25f, "vertex 2 takes the float y");
            t.Equals(drawn[2].z, static_cast<double>(-3.0e7f), "vertex 2 takes the float z");
            t.Equals(drawn[2].q, -0.5f, "q is the packet's");

            std::vector<uint8_t> plain;
            appendTrianglePacket(plain, vertices);
            gs.processGIFPacket(plain.data(), static_cast<uint32_t>(plain.size()));
            t.Equals(batches.size(), static_cast<size_t>(2u), "the next packet draws too");
            if (batches.size() != 2u)
                return;
            t.IsFalse(batches[1].vertices[2].unclipped, "a note does not leak into the next packet");
            t.Equals(batches[1].vertices[2].clipDistance[0], 1.0f, "nor do its plane distances");
            t.Equals(batches[1].vertices[2].x, static_cast<float>(0xFFFFu) / 16.0f, "fixed-point x again");
        });
    }

    void scaleTests(TestCase &tc)
    {
        tc.Run("gsglscale parses PS2X_GL_SCALE and PS2X_GL_ANISO with clamping", [](TestCase &t)
        {
            t.Equals(gsglscale::parseScale(nullptr), 1u, "null -> 1");
            t.Equals(gsglscale::parseScale(""), 1u, "empty -> 1");
            t.Equals(gsglscale::parseScale("0"), 1u, "0 -> 1");
            t.Equals(gsglscale::parseScale("bad"), 1u, "bad -> 1");
            t.Equals(gsglscale::parseScale("3"), 3u, "3 -> 3 (1080p)");
            t.Equals(gsglscale::parseScale("6"), 6u, "6 -> 6 (4K)");
            t.Equals(gsglscale::parseScale("99"), 6u, "99 clamped to 6");

            t.Equals(gsglscale::parseAniso(nullptr), 1u, "null aniso -> 1");
            t.Equals(gsglscale::parseAniso("0"), 1u, "0 aniso -> 1");
            t.Equals(gsglscale::parseAniso("16"), 16u, "16 aniso -> 16");
            t.Equals(gsglscale::parseAniso("32"), 16u, "32 clamped to 16");

            t.IsTrue(gsglscale::parsePostMode(nullptr) == gsglscale::PostMode::None, "null post -> None");
            t.IsTrue(gsglscale::parsePostMode("") == gsglscale::PostMode::None, "empty post -> None");
            t.IsTrue(gsglscale::parsePostMode("off") == gsglscale::PostMode::None, "off post -> None");
            t.IsTrue(gsglscale::parsePostMode("cas") == gsglscale::PostMode::Cas, "cas -> Cas");
            t.IsTrue(gsglscale::parsePostMode("fxaa") == gsglscale::PostMode::Fxaa, "fxaa -> Fxaa");
            t.IsTrue(gsglscale::parsePostMode("both") == gsglscale::PostMode::Both, "both -> Both");
            t.IsTrue(gsglscale::parsePostMode("fxaa+cas") == gsglscale::PostMode::Both, "fxaa+cas -> Both");
        });

        tc.Run("gsglscale scales dimensions and scissor rectangles cleanly", [](TestCase &t)
        {
            t.Equals(gsglscale::scaleDimension(640u, 3u), 1920u, "640 * 3 == 1920");
            t.Equals(gsglscale::scaleDimension(448u, 3u), 1344u, "448 * 3 == 1344");
            const auto sc = gsglscale::scaleScissor(10u, 20u, 639u, 447u, 3u);
            t.Equals(sc.x, 30, "sc.x * 3");
            t.Equals(sc.y, 60, "sc.y * 3");
            t.Equals(sc.w, 1890, "(639 - 10 + 1) * 3");
            t.Equals(sc.h, 1284, "(447 - 20 + 1) * 3");

            const auto emptySc = gsglscale::scaleScissor(100u, 50u, 90u, 50u, 3u);
            t.Equals(emptySc.w, 0, "inverted x1 < x0 yields 0 width");
        });
    }

    void hdTextureTests(TestCase &tc)
    {
        tc.Run("gshdtex formats and parses 64-bit contentKey PNG filenames", [](TestCase &t)
        {
            const uint64_t key = 0x0123456789abcdefULL;
            t.Equals(gshdtex::formatKeyFilename(key), std::string("0123456789abcdef.png"), "format lowercase hex");
            const auto parsed = gshdtex::parseKeyFromFilename("0123456789abcdef.png");
            t.IsTrue(parsed.has_value() && *parsed == key, "parse lowercase");
            const auto parsedUpper = gshdtex::parseKeyFromFilename("0123456789ABCDEF.png");
            t.IsTrue(parsedUpper.has_value() && *parsedUpper == key, "parse uppercase");
            t.IsFalse(gshdtex::parseKeyFromFilename("short.png").has_value(), "reject short");
            t.IsFalse(gshdtex::parseKeyFromFilename("0123456789abcdef.jpg").has_value(), "reject non-png");
            t.IsFalse(gshdtex::parseKeyFromFilename("zzzzzzzzzzzzzzzz.png").has_value(), "reject non-hex");
        });

        tc.Run("GsHdTextureManager dumps RGBA PNG and reloads replacement with exact pixels", [](TestCase &t)
        {
            const std::string dir = "/tmp/ps2_hd_tex_test";
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);

            const uint64_t key = 0xdeadbeefcafebabeULL;
            std::vector<uint32_t> pixels(16u, 0x80204060u);
            pixels[5] = 0x40AABBCCu;

            {
                gshdtex::GsHdTextureManager dumper;
                dumper.init(dir, "");
                t.IsTrue(dumper.dumpingEnabled(), "dumping enabled");
                dumper.dumpRgba(key, 4u, 4u, pixels.data());
                dumper.flush();
                dumper.shutdown();
            }

            {
                gshdtex::GsHdTextureManager loader;
                loader.init("", dir);
                t.IsTrue(loader.indexedCount() >= 1u, "indexed dumped PNG");
                t.IsTrue(loader.hasReplacement(key), "hasReplacement true");
                uint32_t outW = 0u, outH = 0u;
                std::vector<uint8_t> outRgba;
                t.IsTrue(loader.loadReplacementRgba(key, outW, outH, outRgba), "loadReplacementRgba succeeds");
                t.Equals(outW, 4u, "width 4");
                t.Equals(outH, 4u, "height 4");
                t.Equals(outRgba.size(), static_cast<size_t>(64u), "64 bytes");
                t.IsTrue(std::memcmp(outRgba.data(), pixels.data(), 64u) == 0, "exact RGBA8 round-trip");
            }

            std::filesystem::remove_all(dir, ec);
        });
    }
}

void register_ps2_gs_unclipped_tests()
{
    MiniTest::Case("PS2GsUnclipped", [](TestCase &tc)
    {
        noteTests(tc);
        clipSpaceTests(tc);
        frontendTests(tc);
        scaleTests(tc);
        hdTextureTests(tc);
    });
}
