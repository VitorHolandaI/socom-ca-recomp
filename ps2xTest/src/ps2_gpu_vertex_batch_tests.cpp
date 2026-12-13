#include "MiniTest.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_gpu_vertex_batch.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_vu1_native.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
    class GpuBatchRecordingBackend final : public GSRasterBackend
    {
    public:
        struct Event
        {
            enum class Kind { Legacy, GpuBatch } kind;
            uint32_t primType = 0u;
            uint32_t vertexCount = 0u;
            uint32_t indexCount = 0u;
            gsgpubatch::BatchUniforms uniforms{};
            GSDrawState state{};
        };

        explicit GpuBatchRecordingBackend(std::vector<Event> &events) : m_events(events) {}

        void Initialize(uint8_t *, uint32_t) override {}
        void Reset() override {}
        void Submit(const GSPrimitiveBatch &batch) override
        {
            Event ev{};
            ev.kind = Event::Kind::Legacy;
            ev.primType = batch.state.prim.type;
            ev.vertexCount = batch.vertexCount;
            ev.state = batch.state;
            m_events.push_back(ev);
        }
        void SubmitGpuBatch(const gsgpubatch::GpuVertexBatch &batch) override
        {
            Event ev{};
            ev.kind = Event::Kind::GpuBatch;
            ev.primType = batch.state.prim.type;
            ev.vertexCount = static_cast<uint32_t>(batch.vertices.size());
            ev.indexCount = static_cast<uint32_t>(batch.indices.size());
            ev.uniforms = batch.uniforms;
            ev.state = batch.state;
            m_events.push_back(ev);
        }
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
        std::vector<Event> &m_events;
    };

    void appendWords(std::vector<uint8_t> &out, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
    {
        const uint32_t words[4] = {w0, w1, w2, w3};
        const auto *bytes = reinterpret_cast<const uint8_t *>(words);
        out.insert(out.end(), bytes, bytes + sizeof(words));
    }

    std::vector<uint8_t> makePlainPointPacket()
    {
        std::vector<uint8_t> out;
        // NLOOP=1, EOP=1, PRE=1, PRIM=0 (POINT), NREG=2 (RGBAQ, XYZ2)
        appendWords(out, 1u | 0x8000u, (1u << 14) | (0u << 15) | (2u << 28), 0x51u, 0u);
        appendWords(out, 255u, 0u, 0u, 128u);
        appendWords(out, 100u << 4, 200u << 4, 50u << 4, 0u);
        return out;
    }

    void putFloats(std::vector<uint8_t> &data, int32_t qword, const std::array<float, 4> &vals)
    {
        std::memcpy(data.data() + static_cast<size_t>(qword) * 16u, vals.data(), 16u);
    }

    void putInts(std::vector<uint8_t> &data, int32_t qword, const std::array<uint32_t, 4> &vals)
    {
        std::memcpy(data.data() + static_cast<size_t>(qword) * 16u, vals.data(), 16u);
    }

    void setVf(float (&dst)[4], float x, float y, float z, float w)
    {
        dst[0] = x;
        dst[1] = y;
        dst[2] = z;
        dst[3] = w;
    }

    void wireTests(TestCase &tc)
    {
        tc.Run("GPU vertex batch packet round-trips uniforms, vertices and indices", [](TestCase &t)
        {
            gsgpubatch::GpuVertexBatch src{};
            src.uniforms.mvp[0][0] = 1.0f;
            src.uniforms.mvp[3][3] = 2.0f;
            src.uniforms.colourScale[0] = 0.5f;
            src.uniforms.emitColourScale[0] = 1.0f;
            src.uniforms.flags = gsgpubatch::kFlagFog | gsgpubatch::kFlagLight | gsgpubatch::kFlagClamp;
            src.uniforms.primReg = (1u << 31) | 3u;
            src.vertices.push_back({{1.0f, 2.0f, 3.0f}, 0.0f, {0.25f, 0.75f}, 0.0f, 1.0f, {100.0f, 120.0f, 140.0f, 128.0f}});
            src.vertices.push_back({{4.0f, 5.0f, 6.0f}, 1.0f, {0.5f, 0.5f}, 0.0f, 0.0f, {200.0f, 180.0f, 160.0f, 128.0f}});
            src.vertices.push_back({{7.0f, 8.0f, 9.0f}, 0.0f, {0.75f, 0.25f}, 1.0f, 0.0f, {50.0f, 60.0f, 70.0f, 128.0f}});
            src.indices = {0u, 1u, 2u};

            std::vector<uint8_t> pkt;
            gsgpubatch::encodePacket(src, pkt);
            t.IsTrue(pkt.size() >= 16u + sizeof(gsgpubatch::BatchUniforms), "packet includes tag and payload");

            uint64_t tagLo = 0u, tagHi = 0u;
            std::memcpy(&tagLo, pkt.data(), 8u);
            std::memcpy(&tagHi, pkt.data() + 8u, 8u);
            t.IsTrue(gsgpubatch::isBatchTag(tagLo, tagHi), "batch tag is recognised");

            gsgpubatch::GpuVertexBatch dst{};
            t.IsTrue(gsgpubatch::decodePacket(pkt.data() + 16u, static_cast<uint32_t>(pkt.size() - 16u), dst),
                     "decodePacket succeeds");
            t.Equals(dst.vertices.size(), static_cast<size_t>(3u), "3 vertices decoded");
            t.Equals(dst.indices.size(), static_cast<size_t>(3u), "3 indices decoded");
            t.Equals(dst.uniforms.flags, src.uniforms.flags, "flags match");
            t.Equals(dst.uniforms.primReg, src.uniforms.primReg, "primReg match");
            t.IsTrue(std::memcmp(dst.vertices.data(), src.vertices.data(),
                                 3u * sizeof(gsgpubatch::RawVertex)) == 0, "vertices match bit-for-bit");
        });

        tc.Run("decodePacket rejects truncated or out-of-range payloads", [](TestCase &t)
        {
            gsgpubatch::GpuVertexBatch out{};
            t.IsFalse(gsgpubatch::decodePacket(nullptr, 0u, out), "null rejected");
            gsgpubatch::BatchUniforms bad{};
            bad.vertexCount = gsgpubatch::kMaxVertices + 1u;
            bad.indexCount = 3u;
            t.IsFalse(gsgpubatch::decodePacket(reinterpret_cast<const uint8_t *>(&bad), sizeof(bad), out),
                      "vertexCount > kMaxVertices rejected");
            bad.vertexCount = 3u;
            bad.indexCount = 2u; // not multiple of 3
            t.IsFalse(gsgpubatch::decodePacket(reinterpret_cast<const uint8_t *>(&bad), sizeof(bad), out),
                      "non-triangle indexCount rejected");
        });
    }

    void frontendAndArbiterTests(TestCase &tc)
    {
        tc.Run("GS::processGIFPacket dispatches SubmitGpuBatch in order with legacy packets", [](TestCase &t)
        {
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GSRegisters regs{};
            std::vector<GpuBatchRecordingBackend::Event> events;
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), &regs);
            gs.setRasterBackend(std::make_unique<GpuBatchRecordingBackend>(events));

            const std::vector<uint8_t> pt = makePlainPointPacket();
            gsgpubatch::GpuVertexBatch batch{};
            batch.uniforms.primReg = (1u << 31) | static_cast<uint32_t>(GS_PRIM_TRIANGLE);
            batch.vertices.resize(3u);
            batch.indices = {0u, 1u, 2u};
            std::vector<uint8_t> gpuPkt;
            gsgpubatch::encodePacket(batch, gpuPkt);

            GifArbiter arbiter([&](const uint8_t *data, uint32_t size) { gs.processGIFPacket(data, size); });
            arbiter.submit(GifPathId::Path1, pt.data(), static_cast<uint32_t>(pt.size()));
            arbiter.submit(GifPathId::Path1, gpuPkt.data(), static_cast<uint32_t>(gpuPkt.size()));
            arbiter.submit(GifPathId::Path3, pt.data(), static_cast<uint32_t>(pt.size()));
            arbiter.drain();

            t.Equals(events.size(), static_cast<size_t>(3u), "all 3 packets delivered");
            if (events.size() != 3u)
                return;
            t.IsTrue(events[0].kind == GpuBatchRecordingBackend::Event::Kind::Legacy, "first is legacy");
            t.IsTrue(events[1].kind == GpuBatchRecordingBackend::Event::Kind::GpuBatch, "second is GPU batch");
            t.Equals(events[1].primType, static_cast<uint32_t>(GS_PRIM_TRIANGLE), "PRIM applied from batch tag");
            t.IsTrue(events[2].kind == GpuBatchRecordingBackend::Event::Kind::Legacy, "third is PATH3 legacy");
        });
    }

    void mathEquivalenceTests(TestCase &tc)
    {
        tc.Run("GPU reference vertex math matches vu1native transform, light, fog, clamp and emit", [](TestCase &t)
        {
            constexpr int32_t kTop = 400;
            std::vector<uint8_t> vuData(16384u, 0u);
            VU1State state{};
            state.vf[0][3] = 1.0f;
            setVf(state.vf[1], 100.0f, 0.0f, 0.0f, 0.0f);
            setVf(state.vf[2], 0.0f, 100.0f, 0.0f, 0.0f);
            setVf(state.vf[3], 0.0f, 0.0f, 1000.0f, 1.0f);
            setVf(state.vf[4], 2048.0f * 2.0f, 2048.0f * 2.0f, 5000.0f * 2.0f, 2.0f);
            // Lights
            setVf(state.vf[5], 1.0f, 0.0f, 0.0f, 0.0f);
            setVf(state.vf[6], 0.0f, 1.0f, 0.0f, 0.0f);
            setVf(state.vf[7], 0.0f, 0.0f, 1.0f, 0.0f);
            setVf(state.vf[9], 200.0f, 100.0f, 50.0f, 0.0f);
            setVf(state.vf[10], 50.0f, 150.0f, 50.0f, 0.0f);
            setVf(state.vf[11], 0.0f, 0.0f, 120.0f, 0.0f);
            setVf(state.vf[12], 20.0f, 20.0f, 20.0f, 0.0f);
            state.vi[1] = kTop;

            putFloats(vuData, 27, {0.0f, 1.0f, 0.0f, 0.0f});    // intensity = 1.0
            putFloats(vuData, 28, {0.0f, 0.0f, 0.0f, 10.0f});   // fogPoint + bias
            putFloats(vuData, 29, {0.5f, 0.5f, 0.5f, 50.0f});   // fogScale
            putFloats(vuData, 38, {1.0f, 1.0f, 1.0f, 0.0f});    // colourScale
            putFloats(vuData, 327, {1.0f, 1.0f, 1.0f, 1.0f});   // emitColourScale

            putInts(vuData, kTop + 2, {16u, 0u, 3u, 1u}); // vcount=3, tcount=1
            const gsgpubatch::RawVertex raw[3] = {
                {{1.0f, 0.5f, 0.0f}, 0.6f, {0.25f, 0.5f}, 0.8f, 0.0f, {100.0f, 80.0f, 60.0f, 128.0f}},
                {{0.5f, 1.0f, 0.0f}, 0.0f, {0.75f, 0.25f}, 0.6f, 0.8f, {180.0f, 90.0f, 40.0f, 128.0f}},
                {{0.0f, 0.0f, 0.0f}, 1.0f, {0.125f, 0.875f}, 0.0f, 0.0f, {50.0f, 50.0f, 50.0f, 64.0f}},
            };
            for (int i = 0; i < 3; ++i)
                std::memcpy(vuData.data() + static_cast<size_t>(kTop + 4 + i * 3) * 16u, &raw[i], sizeof(raw[i]));

            gsgpubatch::BatchUniforms u{};
            std::memcpy(u.mvp[0], state.vf[1], 16u);
            std::memcpy(u.mvp[1], state.vf[2], 16u);
            std::memcpy(u.mvp[2], state.vf[3], 16u);
            std::memcpy(u.mvp[3], state.vf[4], 16u);
            u.colourScale[0] = u.colourScale[1] = u.colourScale[2] = 1.0f;
            u.emitColourScale[0] = u.emitColourScale[1] = u.emitColourScale[2] = u.emitColourScale[3] = 1.0f;
            u.fogPoint[3] = 10.0f;
            u.fogScale[0] = u.fogScale[1] = u.fogScale[2] = 0.5f;
            u.fogScale[3] = 50.0f;
            for (int i = 0; i < 3; ++i)
            {
                std::memcpy(u.lightDir[i], state.vf[5 + i], 16u);
                std::memcpy(u.lightCol[i], state.vf[9 + i], 16u);
            }
            std::memcpy(u.ambient, state.vf[12], 16u);
            u.flags = gsgpubatch::kFlagFog | gsgpubatch::kFlagLight | gsgpubatch::kFlagClamp;

            vu1native::transformVertices(state, vuData.data(), static_cast<uint32_t>(vuData.size()));
            vu1native::fogVertices(state, vuData.data(), static_cast<uint32_t>(vuData.size()));
            std::memcpy(state.vf[5], u.lightDir[0], 16u);
            std::memcpy(state.vf[6], u.lightDir[1], 16u);
            std::memcpy(state.vf[7], u.lightDir[2], 16u);
            vu1native::lightVertices(state, vuData.data(), static_cast<uint32_t>(vuData.size()));
            vu1native::clampColours(state, vuData.data(), static_cast<uint32_t>(vuData.size()));

            for (int i = 0; i < 3; ++i)
            {
                float stq[4]{}, rgba[4]{}, xyzf[4]{};
                std::memcpy(stq, vuData.data() + static_cast<size_t>(40 + i * 3) * 16u, 16u);
                std::memcpy(rgba, vuData.data() + static_cast<size_t>(41 + i * 3) * 16u, 16u);
                std::memcpy(xyzf, vuData.data() + static_cast<size_t>(42 + i * 3) * 16u, 16u);

                const gsgpubatch::EvalVertexResult gpu = gsgpubatch::evalVertexCpuRef(u, raw[i]);
                t.IsTrue(std::fabs(gpu.screenX - xyzf[0]) < 1e-3f, "screenX matches");
                t.IsTrue(std::fabs(gpu.screenY - xyzf[1]) < 1e-3f, "screenY matches");
                t.IsTrue(std::fabs(gpu.screenZ - xyzf[2]) < 1e-3f, "screenZ matches");
                t.IsTrue(std::fabs(gpu.s - stq[0]) < 1e-5f, "S matches");
                t.IsTrue(std::fabs(gpu.t - stq[1]) < 1e-5f, "T matches");
                t.IsTrue(std::fabs(gpu.q - stq[2]) < 1e-5f, "Q matches");
                t.IsTrue(std::fabs(gpu.r - std::floor(rgba[0])) <= 1.0f, "R matches within 1");
                t.IsTrue(std::fabs(gpu.g - std::floor(rgba[1])) <= 1.0f, "G matches within 1");
                t.IsTrue(std::fabs(gpu.b - std::floor(rgba[2])) <= 1.0f, "B matches within 1");
                t.IsTrue(std::fabs(gpu.fog - std::floor(xyzf[3])) <= 1.0f, "fog matches within 1");
            }
        });
    }

    void vu1DispatchTests(TestCase &tc)
    {
        tc.Run("VU1 PendingGpuBatch emits VGP1 on op38 and materializes vuData[40] on fallback", [](TestCase &t)
        {
            constexpr int32_t kTop = 400;
            std::vector<uint8_t> vuData(16384u, 0u);
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GSRegisters regs{};
            std::vector<GpuBatchRecordingBackend::Event> events;
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), &regs);
            gs.setRasterBackend(std::make_unique<GpuBatchRecordingBackend>(events));

            VU1Interpreter vu;
            vu.reset();
            vu.setFastTiming(true);
            vu.setSkipUnreadFlags(true);
            vu.setNativeVertices(true);
            vu.setGpuVertices(true);
            vu.state().vf[0][3] = 1.0f;
            setVf(vu.state().vf[1], 10.0f, 0.0f, 0.0f, 0.0f);
            setVf(vu.state().vf[2], 0.0f, 10.0f, 0.0f, 0.0f);
            setVf(vu.state().vf[3], 0.0f, 0.0f, 10.0f, 1.0f);
            setVf(vu.state().vf[4], 100.0f, 100.0f, 500.0f, 2.0f);
            vu.state().vi[1] = kTop;

            // Tag at top+1: PRE=1, PRIM=TRIANGLE (3), NREG=3, PACKED
            putInts(vuData, kTop + 1, {0u, (1u << 14) | (3u << 15) | (3u << 28), 0x412u, 0u});
            // Header at top+2: list offset 16, vcount 3, tcount 1
            putInts(vuData, kTop + 2, {16u, 0u, 3u, 1u});
            putFloats(vuData, 38, {1.0f, 1.0f, 1.0f, 0.0f});
            putFloats(vuData, 327, {1.0f, 1.0f, 1.0f, 1.0f});
            putInts(vuData, 329, {290u, 300u, 0u, 0u});
            // Triangle entry at top+16: indices 0, 3, 6, flags bit 0 = 1
            putInts(vuData, kTop + 16, {0u, 3u, 6u, 1u});

            const gsgpubatch::RawVertex raw[3] = {
                {{1.0f, 0.0f, 0.0f}, 0.0f, {0.1f, 0.2f}, 0.0f, 1.0f, {90.0f, 80.0f, 70.0f, 128.0f}},
                {{0.0f, 1.0f, 0.0f}, 0.0f, {0.3f, 0.4f}, 0.0f, 1.0f, {90.0f, 80.0f, 70.0f, 128.0f}},
                {{0.0f, 0.0f, 1.0f}, 0.0f, {0.5f, 0.6f}, 0.0f, 1.0f, {90.0f, 80.0f, 70.0f, 128.0f}},
            };
            for (int i = 0; i < 3; ++i)
                std::memcpy(vuData.data() + static_cast<size_t>(kTop + 4 + i * 3) * 16u, &raw[i], sizeof(raw[i]));

            // Sentinel in vuData[40] to prove op10+op38 skipped writing vuData[40].
            putFloats(vuData, 40, {-999.0f, -999.0f, -999.0f, -999.0f});

            vu.state().pc = vu1native::kTransformEntryPc;
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr),
                     "op10 captured");
            t.IsTrue(vu.hasPendingGpuBatch(), "PendingGpuBatch active after op10");

            vu.state().pc = vu1native::kEmitEntryPc;
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr),
                     "op38 emitted VGP1");
            t.Equals(events.size(), static_cast<size_t>(1u), "1 GpuBatch submitted");
            if (events.size() == 1u)
            {
                t.IsTrue(events[0].kind == GpuBatchRecordingBackend::Event::Kind::GpuBatch, "event is GpuBatch");
                t.Equals(events[0].vertexCount, 3u, "3 vertices in batch");
                t.Equals(events[0].indexCount, 3u, "3 indices in batch");
            }

            float sentinel[4]{};
            std::memcpy(sentinel, vuData.data() + 40u * 16u, 16u);
            t.Equals(sentinel[0], -999.0f, "vuData[40] not touched before fallback");

            // Now simulate an unsupported native command (op90/op58/etc -> kRetaggedEmitEntryPc with invalid/any)
            // Calling kScrollEntryPc with vi14=0 triggers materializePendingGpuBatch then returns false.
            vu.state().pc = vu1native::kScrollEntryPc;
            vu.state().vi[14] = 0;
            vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr);
            t.IsFalse(vu.hasPendingGpuBatch(), "PendingGpuBatch cleared on materialize");
            std::memcpy(sentinel, vuData.data() + 40u * 16u, 16u);
            t.IsTrue(sentinel[0] != -999.0f, "vuData[40] materialized on fallback");
        });
    }

    struct NoopKicker final : vu1native::PacketKicker
    {
        std::vector<std::pair<uint32_t, uint32_t>> kicks;
        void kick(uint32_t qword, uint32_t bytes) override { kicks.emplace_back(qword, bytes); }
    };

    void phase3Tests(TestCase &tc)
    {
        tc.Run("GPU reference math matches vu1native detailPass (op58) and scrollPass (op46)", [](TestCase &t)
        {
            constexpr int32_t kTop = 400;
            std::vector<uint8_t> vuData(16384u, 0u);
            VU1State state{};
            state.vf[0][3] = 1.0f;
            setVf(state.vf[1], 10.0f, 0.0f, 0.0f, 0.0f);
            setVf(state.vf[2], 0.0f, 10.0f, 0.0f, 0.0f);
            setVf(state.vf[3], 0.0f, 0.0f, 10.0f, 1.0f);
            setVf(state.vf[4], 100.0f, 100.0f, 500.0f, 2.0f);
            state.vi[1] = kTop;
            state.vi[14] = 0;

            putFloats(vuData, 38, {1.0f, 1.0f, 1.0f, 0.0f});
            putFloats(vuData, 327, {1.0f, 1.0f, 1.0f, 1.0f});
            putInts(vuData, kTop + 2, {16u, 0u, 3u, 1u});

            // Vertex 0: passes all op58 checks (pos.y < r4.w=5, ny=0.8 > 0.5, viewDot >= 0, normalDot >= 0)
            // Vertex 1: fails normalDot (nz=-1 vs dir.z=1) -> alpha=0
            // Vertex 2: fails height (pos.y=10 >= r4.w=5) -> alpha=0
            const gsgpubatch::RawVertex raw[3] = {
                {{1.0f, 1.0f, 0.0f}, 0.0f, {0.1f, 0.2f}, 0.8f, 0.6f, {50.0f, 60.0f, 70.0f, 128.0f}},
                {{1.0f, 1.0f, 0.0f}, 0.0f, {0.3f, 0.4f}, 0.8f, -1.0f, {50.0f, 60.0f, 70.0f, 128.0f}},
                {{1.0f, 10.0f, 0.0f}, 0.0f, {0.5f, 0.6f}, 0.8f, 0.6f, {50.0f, 60.0f, 70.0f, 128.0f}},
            };
            for (int i = 0; i < 3; ++i)
                std::memcpy(vuData.data() + static_cast<size_t>(kTop + 4 + i * 3) * 16u, &raw[i], sizeof(raw[i]));

            // op58 record at 340 + 0: r0..r5 + EOP NOP tag at 346
            putFloats(vuData, 340, {1.0f, 1.0f, 2.0f, 0.0f}); // r0 = refPoint
            putInts(vuData, 340, {0x3F800000u, 0x3F800000u, 0x40000000u, 9u}); // step = 9
            putFloats(vuData, 341, {0.0f, 0.0f, -1.0f, 1.0f}); // r1: raw dir=(0,0,-1) -> negated=(0,0,1), alphaScale=1
            putFloats(vuData, 342, {0.5f, 0.0f, 0.0f, 0.0f});  // r2: r2.w=0
            putFloats(vuData, 343, {0.0f, 0.5f, 0.0f, 0.5f});  // r3: brightness scale=0.5
            putFloats(vuData, 344, {0.0f, 0.0f, 0.0f, 5.0f});  // r4: height threshold=5.0
            putFloats(vuData, 345, {0.25f, 0.25f, 0.0f, 0.1f}); // r5: dist2 scale=0.1
            // State GIF tag at 346: NLOOP=0, EOP=1
            putInts(vuData, 346, {0x8000u, 1u << 28, 0xFu, 0u});

            gsgpubatch::BatchUniforms u{};
            std::memcpy(u.mvp[0], state.vf[1], 16u);
            std::memcpy(u.mvp[1], state.vf[2], 16u);
            std::memcpy(u.mvp[2], state.vf[3], 16u);
            std::memcpy(u.mvp[3], state.vf[4], 16u);
            u.colourScale[0] = u.colourScale[1] = u.colourScale[2] = 1.0f;
            u.emitColourScale[0] = u.emitColourScale[1] = u.emitColourScale[2] = u.emitColourScale[3] = 1.0f;
            std::memcpy(u.detailRef, vuData.data() + 340u * 16u, 16u);
            std::memcpy(u.detailDirAlpha, vuData.data() + 341u * 16u, 16u);
            for (int r = 0; r < 4; ++r)
                std::memcpy(u.detailProj[r], vuData.data() + static_cast<size_t>(342 + r) * 16u, 16u);
            u.flags = gsgpubatch::kFlagDetail;

            vu1native::transformVertices(state, vuData.data(), static_cast<uint32_t>(vuData.size()));
            NoopKicker kicker;
            vu1native::detailPass(state, vuData.data(), static_cast<uint32_t>(vuData.size()), kicker);

            for (int i = 0; i < 3; ++i)
            {
                float stq[4]{}, rgba[4]{};
                std::memcpy(stq, vuData.data() + static_cast<size_t>(40 + i * 3) * 16u, 16u);
                std::memcpy(rgba, vuData.data() + static_cast<size_t>(41 + i * 3) * 16u, 16u);
                const gsgpubatch::EvalVertexResult gpu = gsgpubatch::evalVertexCpuRef(u, raw[i]);
                t.IsTrue(std::fabs(gpu.s - stq[0]) < 1e-5f, "detail S matches");
                t.IsTrue(std::fabs(gpu.t - stq[1]) < 1e-5f, "detail T matches");
                t.IsTrue(std::fabs(gpu.a - std::floor(rgba[3])) <= 1.0f, "detail alpha matches");
            }
            t.Equals(gsgpubatch::evalVertexCpuRef(u, raw[1]).a, 0.0f, "normalDot < 0 zeroes alpha");
            t.Equals(gsgpubatch::evalVertexCpuRef(u, raw[2]).a, 0.0f, "height >= threshold zeroes alpha");

            // Now test op46 scrollPass scaling ST by 2.5
            state.vi[14] = 9;
            putInts(vuData, 339 + 9, {0u, 0u, 1u, 0u}); // 1 pass
            putInts(vuData, 340 + 9, {0x8000u, 1u << 28, 0xFu, 0u});
            putFloats(vuData, 340 + 9 + 8, {2.5f, 0.0f, 0.0f, 0.0f});
            vu1native::transformVertices(state, vuData.data(), static_cast<uint32_t>(vuData.size()));
            vu1native::scrollPass(state, vuData.data(), static_cast<uint32_t>(vuData.size()), kicker);
            u.flags = gsgpubatch::kFlagScroll;
            u.uvScale[0] = 2.5f;
            float stq0[4]{};
            std::memcpy(stq0, vuData.data() + 40u * 16u, 16u);
            const gsgpubatch::EvalVertexResult gpuScroll = gsgpubatch::evalVertexCpuRef(u, raw[0]);
            t.IsTrue(std::fabs(gpuScroll.s - stq0[0]) < 1e-5f, "scroll S matches");
            t.IsTrue(std::fabs(gpuScroll.t - stq0[1]) < 1e-5f, "scroll T matches");
        });

        tc.Run("VU1 GPU passes handles op58 and op46 without materializing vuData[40]", [](TestCase &t)
        {
            constexpr int32_t kTop = 400;
            std::vector<uint8_t> vuData(16384u, 0u);
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GSRegisters regs{};
            std::vector<GpuBatchRecordingBackend::Event> events;
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), &regs);
            gs.setRasterBackend(std::make_unique<GpuBatchRecordingBackend>(events));

            VU1Interpreter vu;
            vu.reset();
            vu.setFastTiming(true);
            vu.setSkipUnreadFlags(true);
            vu.setNativeVertices(true);
            vu.setGpuVertices(true);
            vu.setGpuPasses(true);
            vu.state().vf[0][3] = 1.0f;
            setVf(vu.state().vf[1], 10.0f, 0.0f, 0.0f, 0.0f);
            setVf(vu.state().vf[2], 0.0f, 10.0f, 0.0f, 0.0f);
            setVf(vu.state().vf[3], 0.0f, 0.0f, 10.0f, 1.0f);
            setVf(vu.state().vf[4], 100.0f, 100.0f, 500.0f, 2.0f);
            vu.state().vi[1] = kTop;
            vu.state().vi[14] = 0;

            putInts(vuData, kTop + 1, {0u, (1u << 14) | (3u << 15) | (3u << 28), 0x412u, 0u});
            putInts(vuData, kTop + 2, {16u, 0u, 3u, 1u});
            putFloats(vuData, 38, {1.0f, 1.0f, 1.0f, 0.0f});
            putFloats(vuData, 327, {1.0f, 1.0f, 1.0f, 1.0f});
            putInts(vuData, 329, {290u, 300u, 0u, 0u});
            putInts(vuData, kTop + 16, {0u, 3u, 6u, 1u});

            putFloats(vuData, 340, {1.0f, 1.0f, 2.0f, 0.0f});
            putInts(vuData, 340, {0x3F800000u, 0x3F800000u, 0x40000000u, 9u});
            putFloats(vuData, 341, {0.0f, 0.0f, -1.0f, 1.0f});
            putFloats(vuData, 342, {0.5f, 0.0f, 0.0f, 0.0f});
            putFloats(vuData, 343, {0.0f, 0.5f, 0.0f, 0.5f});
            putFloats(vuData, 344, {0.0f, 0.0f, 0.0f, 5.0f});
            putFloats(vuData, 345, {0.25f, 0.25f, 0.0f, 0.1f});
            putInts(vuData, 346, {0x8000u, 1u << 28, 0xFu, 0u});

            putInts(vuData, 339 + 9, {0u, 0u, 1u, 0u});
            putInts(vuData, 340 + 9, {0x8000u, 1u << 28, 0xFu, 0u});
            putFloats(vuData, 340 + 9 + 8, {2.0f, 0.0f, 0.0f, 0.0f});

            // Sentinel in vuData[40] to verify zero CPU materialization.
            putFloats(vuData, 40, {-777.0f, -777.0f, -777.0f, -777.0f});

            vu.state().pc = vu1native::kTransformEntryPc;
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr), "op10");
            vu.state().pc = vu1native::kEmitEntryPc;
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr), "op38 base");
            vu.state().pc = vu1native::kDetailEntryPc;
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr), "op58");
            t.Equals(vu.state().pc, vu1native::kEmitEntryPc, "op58 jumps to op38");
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr), "op38 detail");
            vu.state().pc = vu1native::kScrollEntryPc;
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr), "op46");
            t.Equals(vu.state().pc, vu1native::kEmitEntryPc, "op46 jumps to op38");
            t.IsTrue(vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr), "op38 scroll");

            t.Equals(events.size(), static_cast<size_t>(3u), "3 GpuBatch events submitted (base + detail + scroll)");
            if (events.size() == 3u)
            {
                t.IsTrue((events[1].uniforms.flags & gsgpubatch::kFlagDetail) != 0u, "second batch has kFlagDetail");
                t.IsTrue((events[2].uniforms.flags & gsgpubatch::kFlagScroll) != 0u, "third batch has kFlagScroll");
                t.Equals(events[2].uniforms.uvScale[0], 2.0f, "scroll uvScale is 2.0");
            }
            float sentinel[4]{};
            std::memcpy(sentinel, vuData.data() + 40u * 16u, 16u);
            t.Equals(sentinel[0], -777.0f, "vuData[40] untouched across op58 and op46");
        });

        tc.Run("VU1 GPU batch survives op98/op100 and is drawn again by op62", [](TestCase &t)
        {
            constexpr int32_t kTop = 400;
            std::vector<uint8_t> vuData(16384u, 0u);
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GSRegisters regs{};
            std::vector<GpuBatchRecordingBackend::Event> events;
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), &regs);
            gs.setRasterBackend(std::make_unique<GpuBatchRecordingBackend>(events));

            VU1Interpreter vu;
            vu.reset();
            vu.setFastTiming(true);
            vu.setSkipUnreadFlags(true);
            vu.setNativeVertices(true);
            vu.setGpuVertices(true);
            vu.state().vf[0][3] = 1.0f;
            vu.state().vi[1] = kTop;
            // Tags: PRIM=TRIANGLE at top+1, PRIM=STRIP at the shared qword 26.
            putInts(vuData, kTop + 1, {0u, (1u << 14) | (3u << 15) | (3u << 28), 0x412u, 0u});
            putInts(vuData, 26, {0u, (1u << 14) | (4u << 15) | (3u << 28), 0x412u, 0u});
            putInts(vuData, kTop + 2, {16u, 0u, 3u, 1u});
            putInts(vuData, 329, {290u, 300u, 0u, 0u});
            putInts(vuData, kTop + 16, {0u, 3u, 6u, 1u});

            const auto run = [&](uint32_t pc)
            {
                vu.state().pc = pc;
                return vu.runNativeCommandForTest(vuData.data(), static_cast<uint32_t>(vuData.size()), gs, nullptr);
            };
            t.IsTrue(run(vu1native::kTransformEntryPc), "op10");
            t.IsTrue(run(vu1native::kEmitEntryPc), "op38");
            for (const uint32_t pc : {0x20E8u, 0x20F0u, 0x20F8u, 0x2100u, 0x2108u, 0x2110u, 0x2118u})
                t.IsTrue(vu1native::isGpuBatchSafePc(pc), "op98 and op100 keep the batch on the GPU");
            t.IsTrue(vu1native::isGpuBatchSafePc(vu1native::kRetaggedEmitEntryPc), "op62 is GPU safe");
            t.IsTrue(run(vu1native::kRetaggedEmitEntryPc), "op62");
            t.IsTrue(vu.hasPendingGpuBatch(), "still pending, nothing went back to the CPU");
            t.Equals(events.size(), static_cast<size_t>(2u), "drawn twice");
            if (events.size() == 2u)
                t.IsTrue(events[0].uniforms.primReg != events[1].uniforms.primReg, "second tag comes from qword 26");
        });
    }
}

void register_ps2_gpu_vertex_batch_tests()
{
    MiniTest::Case("PS2GpuVertexBatch", [](TestCase &tc)
    {
        wireTests(tc);
        frontendAndArbiterTests(tc);
        mathEquivalenceTests(tc);
        vu1DispatchTests(tc);
        phase3Tests(tc);
    });
}
