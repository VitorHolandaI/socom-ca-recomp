#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "runtime/gs/gs_texture_source.h"
#include "runtime/gs/gs_source_stamp_memo.h"
#include "ps2_log.h"
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace GSInternal;

namespace
{
    float fabsQ(float q)
    {
        return (std::fabs(q) > 1.0e-8f) ? q : 1.0f;
    }

    u16 Rgba8888ToRgba5551(u32 c)
    {
        uint32_t r = ((c >> 0) & 0xFF) >> 3;
        uint32_t g = ((c >> 8) & 0xFF) >> 3;
        uint32_t b = ((c >> 16) & 0xFF) >> 3;
        uint32_t a = ((c >> 24) & 0xFF) >> 7;

        return (r | (g << 5) | (b << 10) | (a << 15));
    }

    u32 Rgba5551ToRgba8888(u16 c)
    {
        u32 r = ((c >> 0) & 0x1F) << 3;
        u32 g = ((c >> 5) & 0x1F) << 3;
        u32 b = ((c >> 10) & 0x1F) << 3;
        u32 a = ((c >> 15) & 0x01) << 7;

        return (r | (g << 8) | (b << 16) | (a << 24));
    }

    u32 pack32(u8 r, u8 g, u8 b, u8 a)
    {
        return static_cast<u32>(r) | (g << 8) | (b << 16) | (a << 24);
    }

    uint32_t applyTexa(const GSTexaReg &texa, uint8_t psm, uint32_t texel)
    {
        if (psm == GS_PSM_CT32)
            return texel;

        const uint8_t r = static_cast<uint8_t>(texel & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((texel >> 8) & 0xFFu);
        const uint8_t b = static_cast<uint8_t>((texel >> 16) & 0xFFu);
        const bool rgbZero = r == 0u && g == 0u && b == 0u;
        uint8_t a = static_cast<uint8_t>((texel >> 24) & 0xFFu);

        switch (psm)
        {
        case GS_PSM_CT24:
            a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            if ((a & 0x80u) != 0u)
                a = texa.ta1;
            else
                a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        default:
            break;
        }

        return (texel & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
    }

    uint32_t addrPSMCT16Family(uint32_t basePtr, uint32_t width, uint8_t psm, uint32_t x, uint32_t y)
    {
        switch (psm)
        {
        case GS_PSM_CT16:
            return GSPSMCT16::addrPSMCT16(basePtr, width, x, y);
        case GS_PSM_CT16S:
            return GSPSMCT16::addrPSMCT16S(basePtr, width, x, y);
        case GS_PSM_Z16:
            return GSPSMCT16::addrPSMZ16(basePtr, width, x, y);
        case GS_PSM_Z16S:
            return GSPSMCT16::addrPSMZ16S(basePtr, width, x, y);
        default:
            return 0u;
        }
    }

    std::atomic<uint32_t> s_debugPrimitiveCount{0};
    std::atomic<uint32_t> s_debugPixelCount{0};
    std::atomic<uint32_t> s_debugContext1PrimitiveCount{0};
    std::atomic<uint32_t> s_debugFbp150PixelCount{0};
    std::atomic<uint64_t> s_texCacheVramGen{1u};
    std::atomic<uint64_t> s_texCacheClutGen{1u};
    std::atomic<uint64_t> s_gsFinishCount{0u};

    inline u32 maskZForPsm(u32 z, u32 zpsm)
    {
        if (zpsm == GS_PSM_Z16 || zpsm == GS_PSM_Z16S)
            return z & 0xFFFFu;
        if (zpsm == GS_PSM_Z24)
            return z & 0xFFFFFFu;
        return z;
    }

    class ScanlinePool
    {
    public:
        static constexpr int kTotalThreads = 8;

        ScanlinePool()
        {
            m_workers.reserve(kTotalThreads - 1);
            for (int tid = 1; tid < kTotalThreads; ++tid)
            {
                m_workers.emplace_back([this, tid]() { workerLoop(tid); });
            }
        }

        ~ScanlinePool()
        {
            {
                std::lock_guard<std::mutex> lock(m_mtx);
                m_stop = true;
                ++m_generation;
            }
            m_cvWork.notify_all();
            for (auto &t : m_workers)
            {
                if (t.joinable())
                    t.join();
            }
        }

        void run(int minY, int maxY, const std::function<void(int, int)> &fn)
        {
            {
                std::lock_guard<std::mutex> lock(m_mtx);
                m_yMin = minY;
                m_yMax = maxY;
                m_task = &fn;
                m_remaining.store(kTotalThreads - 1, std::memory_order_release);
                ++m_generation;
            }
            m_cvWork.notify_all();

            runSlice(0);

            if (m_remaining.load(std::memory_order_acquire) != 0)
            {
                std::unique_lock<std::mutex> lock(m_mtx);
                m_cvDone.wait(lock, [this]() { return m_remaining.load(std::memory_order_acquire) == 0; });
            }
        }

    private:
        void runSlice(int tid)
        {
            const int totalRows = m_yMax - m_yMin + 1;
            const int rowsPerThread = (totalRows + kTotalThreads - 1) / kTotalThreads;
            const int yStart = m_yMin + tid * rowsPerThread;
            const int yEnd = std::min(m_yMax, yStart + rowsPerThread - 1);
            if (yStart <= yEnd)
            {
                (*m_task)(yStart, yEnd);
            }
        }

        void workerLoop(int tid)
        {
            uint64_t seenGen = 0u;
            for (;;)
            {
                {
                    std::unique_lock<std::mutex> lock(m_mtx);
                    m_cvWork.wait(lock, [this, seenGen]() { return m_stop || m_generation != seenGen; });
                    if (m_stop)
                        return;
                    seenGen = m_generation;
                }
                runSlice(tid);
                if (m_remaining.fetch_sub(1, std::memory_order_acq_rel) == 1)
                {
                    std::lock_guard<std::mutex> lock(m_mtx);
                    m_cvDone.notify_one();
                }
            }
        }

        std::mutex m_mtx;
        std::condition_variable m_cvWork;
        std::condition_variable m_cvDone;
        std::atomic<int> m_remaining{0};
        uint64_t m_generation = 0u;
        bool m_stop = false;
        int m_yMin = 0;
        int m_yMax = 0;
        const std::function<void(int, int)> *m_task = nullptr;
        std::vector<std::thread> m_workers;
    };

    ScanlinePool &getScanlinePool()
    {
        static ScanlinePool pool;
        return pool;
    }

    struct DecodedTexEntry
    {
        uint64_t vramGen = 0u;
        uint64_t clutGen = 0u;
        const uint8_t *vramPtr = nullptr;
        uint32_t tbp0 = 0u;
        uint32_t tbw = 0u;
        uint32_t cbp = 0u;
        uint32_t texaRaw = 0u;
        uint16_t texW = 0u;
        uint16_t texH = 0u;
        uint8_t psm = 0u;
        uint8_t cpsm = 0u;
        uint8_t csm = 0u;
        uint8_t csa = 0u;
        uint64_t sourceStamp = 0u;
        std::vector<uint32_t> pixels;
    };

    // PS2X_TRACE_TEXCACHE=1: how often a VRAM write really changed a texture.
    void traceTextureCache(bool reused)
    {
        static const bool enabled = std::getenv("PS2X_TRACE_TEXCACHE") != nullptr;
        if (!enabled)
            return;
        static std::atomic<uint64_t> reuses{0u};
        static std::atomic<uint64_t> decodes{0u};
        (reused ? reuses : decodes).fetch_add(1u, std::memory_order_relaxed);
        const uint64_t total = reuses.load() + decodes.load();
        if (total % 2000u == 0u)
            std::fprintf(stderr, "[texcache] reused=%llu decoded=%llu\n",
                         static_cast<unsigned long long>(reuses.load()),
                         static_cast<unsigned long long>(decodes.load()));
    }

    // Everything the decoded pixels depend on besides the cache key fields.
    uint64_t textureSourceStamp(const uint8_t *vram, const std::array<uint16_t, 512> &clut,
                                const GSDrawState &state)
    {
        const auto &tex = state.context.tex0;
        const uint64_t texels = gsHashTextureSource(vram, tex.tbp0, tex.tbw, tex.psm,
                                                    state.textureWidth, state.textureHeight);
        return texels ^ (gsHashTextureClut(clut, tex.psm) * 0x9E3779B97F4A7C15ull);
    }

    inline uint32_t lookupClutFast(const std::array<uint16_t, 512> &clut,
                                   const GSTexaReg &texa,
                                   uint8_t index,
                                   uint8_t cpsm,
                                   uint8_t csm,
                                   uint8_t csa,
                                   uint8_t sourcePsm)
    {
        const bool sixteenBit = cpsm == GS_PSM_CT16 || cpsm == GS_PSM_CT16S;
        const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
        const uint32_t clutBase = (static_cast<uint32_t>(csa) & csaMask) << 4u;
        const bool fourBit = (sourcePsm == GS_PSM_T4 || sourcePsm == GS_PSM_T4HL || sourcePsm == GS_PSM_T4HH);
        const bool eightBit = (sourcePsm == GS_PSM_T8 || sourcePsm == GS_PSM_T8H);
        const uint32_t sourceIndex = fourBit ? (static_cast<uint32_t>(index) & 0x0Fu) : static_cast<uint32_t>(index);

        uint32_t clutIndex = (clutBase + sourceIndex) & (sixteenBit ? 0x1FFu : 0x0FFu);
        if (!sixteenBit && csm == 0u && eightBit)
        {
            const uint32_t block = std::min((sourceIndex & 0xF0u) + clutBase, 240u);
            clutIndex = block + (sourceIndex & 0x0Fu);
        }

        switch (cpsm)
        {
        case GS_PSM_CT32:
        {
            const uint32_t raw = static_cast<uint32_t>(clut[clutIndex]) | (static_cast<uint32_t>(clut[clutIndex + 256u]) << 16u);
            return applyTexa(texa, cpsm, raw);
        }
        case GS_PSM_CT24:
        {
            const uint32_t raw = static_cast<uint32_t>(clut[clutIndex]) | (static_cast<uint32_t>(clut[clutIndex + 256u]) << 16u);
            return applyTexa(texa, cpsm, raw & 0x00FFFFFFu);
        }
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            return applyTexa(texa, cpsm, Rgba5551ToRgba8888(clut[clutIndex]));
        default:
            return 0xFFFF00FFu;
        }
    }

    const uint32_t *getOrDecodeTexture(const uint8_t *vram,
                                       GSMem::TexturePageCache &pageCache,
                                       const std::array<uint16_t, 512> &clut,
                                       const GSDrawState &state)
    {
        const int texW = state.textureWidth;
        const int texH = state.textureHeight;
        if (!vram || texW <= 0 || texH <= 0 || texW * texH > 1024 * 1024)
            return nullptr;

        const auto &tex = state.context.tex0;
        const uint64_t vramGen = s_texCacheVramGen.load(std::memory_order_acquire);
        const uint64_t clutGen = s_texCacheClutGen.load(std::memory_order_acquire);
        const uint32_t texaRaw = static_cast<uint32_t>(state.texa.ta0) |
                                 (static_cast<uint32_t>(state.texa.ta1) << 8u) |
                                 (static_cast<uint32_t>(state.texa.aem ? 1u : 0u) << 16u);

        constexpr size_t kCacheSize = 64u;
        thread_local std::array<DecodedTexEntry, kCacheSize> cache;
        const size_t slot = (static_cast<size_t>(tex.tbp0) * 2654435761u ^
                             (static_cast<size_t>(tex.psm) << 7u) ^
                             (static_cast<size_t>(tex.csa) << 13u) ^
                             static_cast<size_t>(tex.cbp)) &
                            (kCacheSize - 1u);
        DecodedTexEntry &entry = cache[slot];
        const bool sameShape = entry.vramPtr == vram &&
            entry.tbp0 == tex.tbp0 &&
            entry.tbw == tex.tbw &&
            entry.psm == tex.psm &&
            entry.texW == static_cast<uint16_t>(texW) &&
            entry.texH == static_cast<uint16_t>(texH) &&
            entry.cbp == tex.cbp &&
            entry.cpsm == tex.cpsm &&
            entry.csm == tex.csm &&
            entry.csa == tex.csa &&
            entry.texaRaw == texaRaw &&
            entry.pixels.size() == static_cast<size_t>(texW * texH);
        if (sameShape && entry.vramGen == vramGen && entry.clutGen == clutGen)
            return entry.pixels.data();

        const bool byContent = gsTextureSourceHashEnabled();
        const uint64_t sourceStamp = byContent ? textureSourceStamp(vram, clut, state) : 0u;
        if (byContent && sameShape && entry.sourceStamp == sourceStamp)
        {
            entry.vramGen = vramGen;
            entry.clutGen = clutGen;
            traceTextureCache(true);
            return entry.pixels.data();
        }
        traceTextureCache(false);
        // The page copy may predate an upload; decode what was just hashed.
        if (byContent)
            pageCache.Invalidate();
        entry.sourceStamp = sourceStamp;

        entry.vramGen = vramGen;
        entry.clutGen = clutGen;
        entry.vramPtr = vram;
        entry.tbp0 = tex.tbp0;
        entry.tbw = tex.tbw;
        entry.psm = tex.psm;
        entry.texW = static_cast<uint16_t>(texW);
        entry.texH = static_cast<uint16_t>(texH);
        entry.cbp = tex.cbp;
        entry.cpsm = tex.cpsm;
        entry.csm = tex.csm;
        entry.csa = tex.csa;
        entry.texaRaw = texaRaw;
        entry.pixels.resize(static_cast<size_t>(texW * texH));

        for (int y = 0; y < texH; ++y)
        {
            uint32_t *row = entry.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(texW);
            for (int x = 0; x < texW; ++x)
            {
                const u32 out = GSMem::ReadTexture(pageCache, vram, tex.psm, tex.tbp0, tex.tbw, x, y);
                uint32_t rgba = 0xFFFF00FFu;
                switch (tex.psm)
                {
                case GS_PSM_CT32:
                case GS_PSM_Z32:
                case GS_PSM_CT24:
                case GS_PSM_Z24:
                    rgba = applyTexa(state.texa, tex.psm, out);
                    break;
                case GS_PSM_CT16:
                case GS_PSM_CT16S:
                case GS_PSM_Z16:
                case GS_PSM_Z16S:
                    rgba = applyTexa(state.texa, tex.psm, Rgba5551ToRgba8888(out));
                    break;
                case GS_PSM_T8:
                case GS_PSM_T8H:
                case GS_PSM_T4:
                case GS_PSM_T4HL:
                case GS_PSM_T4HH:
                    rgba = lookupClutFast(clut, state.texa, static_cast<u8>(out), tex.cpsm, tex.csm, tex.csa, tex.psm);
                    break;
                default:
                    break;
                }
                row[x] = rgba;
            }
        }
        return entry.pixels.data();
    }

    inline int fastWrapCoord(int coordinate,
                             int textureSize,
                             uint8_t mode,
                             uint16_t regionMin,
                             uint16_t regionMax)
    {
        const uint32_t mask = static_cast<uint32_t>(textureSize - 1);
        if (mode == 0u)
            return static_cast<int>(static_cast<uint32_t>(coordinate) & mask);
        if (mode == 1u)
            return (coordinate < 0) ? 0 : ((coordinate >= textureSize) ? (textureSize - 1) : coordinate);
        int wrapped = (mode == 2u)
                          ? std::min(std::max(coordinate, static_cast<int>(regionMin)), static_cast<int>(regionMax))
                          : static_cast<int>((static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(regionMin)) | static_cast<uint32_t>(regionMax));
        return static_cast<int>(static_cast<uint32_t>(wrapped) & mask);
    }

    inline uint32_t sampleDecodedTexel(const uint32_t *pixels,
                                       int texW,
                                       int texH,
                                       uint8_t wrapU,
                                       uint8_t wrapV,
                                       uint16_t minU,
                                       uint16_t maxU,
                                       uint16_t minV,
                                       uint16_t maxV,
                                       float texUf,
                                       float texVf,
                                       bool linearFilter)
    {
        if (!linearFilter)
        {
            const int su = fastWrapCoord(static_cast<int>(texUf), texW, wrapU, minU, maxU);
            const int sv = fastWrapCoord(static_cast<int>(texVf), texH, wrapV, minV, maxV);
            return pixels[static_cast<size_t>(sv) * static_cast<size_t>(texW) + static_cast<size_t>(su)];
        }

        const float sampleU = texUf - 0.5f;
        const float sampleV = texVf - 0.5f;
        auto fastFloor = [](float v) -> int
        {
            const int i = static_cast<int>(v);
            return (v < static_cast<float>(i)) ? (i - 1) : i;
        };
        const int u0i = fastFloor(sampleU);
        const int v0i = fastFloor(sampleV);
        const uint32_t fx = static_cast<uint32_t>((sampleU - static_cast<float>(u0i)) * 256.0f + 0.5f);
        const uint32_t fy = static_cast<uint32_t>((sampleV - static_cast<float>(v0i)) * 256.0f + 0.5f);

        const int u0 = fastWrapCoord(u0i, texW, wrapU, minU, maxU);
        const int u1 = fastWrapCoord(u0i + 1, texW, wrapU, minU, maxU);
        const int v0 = fastWrapCoord(v0i, texH, wrapV, minV, maxV);
        const int v1 = fastWrapCoord(v0i + 1, texH, wrapV, minV, maxV);

        const uint32_t c00 = pixels[static_cast<size_t>(v0) * static_cast<size_t>(texW) + static_cast<size_t>(u0)];
        const uint32_t c10 = pixels[static_cast<size_t>(v0) * static_cast<size_t>(texW) + static_cast<size_t>(u1)];
        const uint32_t c01 = pixels[static_cast<size_t>(v1) * static_cast<size_t>(texW) + static_cast<size_t>(u0)];
        const uint32_t c11 = pixels[static_cast<size_t>(v1) * static_cast<size_t>(texW) + static_cast<size_t>(u1)];

        const uint32_t invFx = 256u - fx;
        const uint32_t invFy = 256u - fy;
        const uint32_t rb0 = (((c00 & 0x00FF00FFu) * invFx + (c10 & 0x00FF00FFu) * fx) >> 8u) & 0x00FF00FFu;
        const uint32_t ga0 = ((((c00 >> 8u) & 0x00FF00FFu) * invFx + ((c10 >> 8u) & 0x00FF00FFu) * fx) >> 8u) & 0x00FF00FFu;
        const uint32_t rb1 = (((c01 & 0x00FF00FFu) * invFx + (c11 & 0x00FF00FFu) * fx) >> 8u) & 0x00FF00FFu;
        const uint32_t ga1 = ((((c01 >> 8u) & 0x00FF00FFu) * invFx + ((c11 >> 8u) & 0x00FF00FFu) * fx) >> 8u) & 0x00FF00FFu;

        const uint32_t rb = ((rb0 * invFy + rb1 * fy) >> 8u) & 0x00FF00FFu;
        const uint32_t ga = ((ga0 * invFy + ga1 * fy) >> 8u) & 0x00FF00FFu;
        return rb | (ga << 8u);
    }

    int wrapTextureCoordinate(int coordinate,
                              int textureSize,
                              uint8_t mode,
                              uint16_t regionMin,
                              uint16_t regionMax)
    {
        switch (mode & 0x3u)
        {
        case 0: // REPEAT
            return static_cast<int>(static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(textureSize - 1));
        case 1: // CLAMP
            return clampInt(coordinate, 0, textureSize - 1);
        case 2: // REGION_CLAMP
            return std::min(std::max(coordinate, static_cast<int>(regionMin)), static_cast<int>(regionMax));
        case 3: // REGION_REPEAT
            return static_cast<int>((static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(regionMin)) | static_cast<uint32_t>(regionMax));
        default:
            return coordinate;
        }
    }

    bool passesAlphaTest(uint64_t testReg, uint8_t alpha)
    {
        if ((testReg & 0x1u) == 0u)
            return true;

        const uint8_t atst = static_cast<uint8_t>((testReg >> 1) & 0x7u);
        const uint8_t aref = static_cast<uint8_t>((testReg >> 4) & 0xFFu);

        switch (atst)
        {
        case 0:
            return false;
        case 1:
            return true;
        case 2:
            return alpha < aref;
        case 3:
            return alpha <= aref;
        case 4:
            return alpha == aref;
        case 5:
            return alpha >= aref;
        case 6:
            return alpha > aref;
        case 7:
            return alpha != aref;
        default:
            return true;
        }
    }

    struct PixelWriteMask
    {
        bool writeRgb = true;
        bool writeAlpha = true;
        bool writeDepth = true;

        bool writesFramebuffer() const
        {
            return writeRgb || writeAlpha;
        }

        bool writesAnything() const
        {
            return writesFramebuffer() || writeDepth;
        }
    };

    PixelWriteMask classifyAlphaTest(uint64_t testReg, uint8_t alpha, uint8_t framePsm)
    {
        const bool pass = passesAlphaTest(testReg, alpha);
        if (pass)
            return {};

        // TEST.AFAIL controls what happens when the alpha comparison fails.
        switch (static_cast<uint8_t>((testReg >> 12) & 0x3u))
        {
        case 1: // FB_ONLY
            return {true, true, false};
        case 2: // ZB_ONLY
            return {false, false, true};
        case 3: // RGB_ONLY
            // RGB_ONLY is only distinct for RGBA32. The GS treats it as
            // FB_ONLY for RGB24 and RGBA16 framebuffers.
            if (framePsm == GS_PSM_CT32)
                return {true, false, false};
            return {true, true, false};
        case 0: // KEEP
        default:
            return {false, false, false};
        }
    }

    bool passesDestinationAlphaTest(uint64_t testReg, uint8_t framePsm, uint32_t rawFramebufferPixel)
    {
        const bool date = ((testReg >> 14) & 0x1u) != 0u;
        if (!date)
            return true;

        const bool datm = ((testReg >> 15) & 0x1u) != 0u;
        switch (framePsm)
        {
        case GS_PSM_CT32:
            return (((rawFramebufferPixel >> 31) & 0x1u) != 0u) == datm;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            return (((rawFramebufferPixel >> 15) & 0x1u) != 0u) == datm;
        case GS_PSM_CT24:
            // RGB24 has no destination alpha, so DATE always passes.
            return true;
        default:
            return true;
        }
    }

    struct TextureCombineResult
    {
        uint8_t r;
        uint8_t g;
        uint8_t b;
        uint8_t a;
    };

    TextureCombineResult combineTexture(const GSTex0Reg &tex,
                                        uint8_t vr,
                                        uint8_t vg,
                                        uint8_t vb,
                                        uint8_t va,
                                        uint8_t tr,
                                        uint8_t tg,
                                        uint8_t tb,
                                        uint8_t ta)
    {
        const bool textureHasAlpha = tex.tcc != 0u;
        TextureCombineResult out{tr, tg, tb, textureHasAlpha ? ta : va};

        switch (tex.tfx)
        {
        case 0: // MODULATE
            out.r = clampU8((tr * vr) >> 7);
            out.g = clampU8((tg * vg) >> 7);
            out.b = clampU8((tb * vb) >> 7);
            out.a = textureHasAlpha ? clampU8((ta * va) >> 7) : va;
            break;
        case 1: // DECAL
            out.r = tr;
            out.g = tg;
            out.b = tb;
            out.a = textureHasAlpha ? ta : va;
            break;
        case 2: // HIGHLIGHT
            out.r = clampU8(((tr * vr) >> 7) + va);
            out.g = clampU8(((tg * vg) >> 7) + va);
            out.b = clampU8(((tb * vb) >> 7) + va);
            out.a = textureHasAlpha ? clampU8(ta + va) : va;
            break;
        case 3: // HIGHLIGHT2
            out.r = clampU8(((tr * vr) >> 7) + va);
            out.g = clampU8(((tg * vg) >> 7) + va);
            out.b = clampU8(((tb * vb) >> 7) + va);
            out.a = textureHasAlpha ? ta : va;
            break;
        default:
            out.r = tr;
            out.g = tg;
            out.b = tb;
            out.a = textureHasAlpha ? ta : va;
            break;
        }

        return out;
    }

    uint32_t swizzleClutIndexCSM1(uint32_t index)
    {
        // CSM1 swaps address bits 3 and 4. Preserve the remaining bits:
        // 16-bit CLUTs expose a ninth address bit through CSA[4].
        return (index & ~0x18u) | ((index & 0x08u) << 1u) | ((index & 0x10u) >> 1u);
    }

    bool isFourBitIndexedPsm(uint8_t psm)
    {
        return psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
    }

    bool isEightBitIndexedPsm(uint8_t psm)
    {
        return psm == GS_PSM_T8 || psm == GS_PSM_T8H;
    }

    uint8_t lerpChannel(uint8_t c00, uint8_t c10, uint8_t c01, uint8_t c11, float fx, float fy)
    {
        const float top = static_cast<float>(c00) + (static_cast<float>(c10) - static_cast<float>(c00)) * fx;
        const float bottom = static_cast<float>(c01) + (static_cast<float>(c11) - static_cast<float>(c01)) * fx;
        return clampU8(static_cast<int>(std::lround(top + (bottom - top) * fy)));
    }
}

namespace
{
    static constexpr uint32_t kDefaultDisplayWidth = 640u;
    static constexpr uint32_t kDefaultDisplayHeight = 448u;
    static constexpr uint32_t kHostFrameWidth = 640u;
    static constexpr uint32_t kHostFrameHeight = 512u;

    uint16_t encodeFramePixelPSMCT16(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        return static_cast<uint16_t>(((r >> 3) & 0x1Fu) |
                                     (((g >> 3) & 0x1Fu) << 5) |
                                     (((b >> 3) & 0x1Fu) << 10) |
                                     ((a >= 0x40u) ? 0x8000u : 0u));
    }

    // GS DISPLAY layout (manual + PCSX2): DW at [0..11], DH at [12..23],
    // MAGH at [23..26], MAGV at [27..28], DX at [32..43], DY at [44..55].
    // Decoding DW/DH from the DX/DY fields produced the bogus "354x512".
    void decodeDisplaySize(uint64_t display64, uint32_t &outWidth, uint32_t &outHeight)
    {
        // PS2X_TRACE_PRESENT: the presented size comes from this decode, so log
        // the raw DISPLAY register next to it once the size changes.
        static const bool tracePresent = std::getenv("PS2X_TRACE_PRESENT") != nullptr;
        {
            static uint32_t presentLogs = 0u;
            static uint64_t lastDisplay = 0u;
            if (tracePresent && (presentLogs < 6u || display64 != lastDisplay))
            {
                ++presentLogs;
                lastDisplay = display64;
                std::fprintf(stderr,
                             "[present] display1=0x%016llx\n",
                             static_cast<unsigned long long>(display64));
            }
        }
        // ps2tek DISPLAY1 layout: DX [0..10], DY [12..22], MAGH [23..25],
        // MAGV [26..28], DW [32..43], DH [44..55]. DW/DH live in the upper
        // word; reading the low 24 bits returned the offsets instead, which
        // presented a 160x512 slice of a 640x448 frame.
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x0FFFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x07u);

        outWidth = (dw + 1u) / (magh + 1u);
        outHeight = dh + 1u;
        if (outWidth < 64u || outHeight < 64u)
        {
            outWidth = kDefaultDisplayWidth;
            outHeight = kDefaultDisplayHeight;
        }
        outWidth = std::min<uint32_t>(outWidth, kHostFrameWidth);
        outHeight = std::min<uint32_t>(outHeight, kHostFrameHeight);
    }

    // GS DISPFB layout: FBP [0..8], FBW [9..14], PSM [15..19],
    // DBX [32..42], DBY [43..53].
    GSFrameReg decodeDisplayFrame(uint64_t dispfb64)
    {
        GSFrameReg frame{};
        frame.fbp = static_cast<uint32_t>(dispfb64 & 0x1FFu);
        frame.fbw = static_cast<uint32_t>((dispfb64 >> 9) & 0x3Fu);
        frame.psm = static_cast<uint8_t>((dispfb64 >> 15) & 0x1Fu);
        return frame;
    }

    struct GSDisplayReadOrigin
    {
        uint32_t x = 0u;
        uint32_t y = 0u;
    };

    GSDisplayReadOrigin decodeDisplayReadOrigin(uint64_t dispfb64)
    {
        return {
            static_cast<uint32_t>((dispfb64 >> 32) & 0x7FFu),
            static_cast<uint32_t>((dispfb64 >> 43) & 0x7FFu)};
    }

    bool hasDisplaySetup(uint64_t display64, const GSFrameReg &frame)
    {
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);
        return frame.fbw != 0u || dw != 0u || dh != 0u || magh != 0u;
    }

    struct GSPmodeState
    {
        bool enableCrt1 = false;
        bool enableCrt2 = false;
        bool mmod = false;
        bool amod = false;
        bool slbg = false;
        uint8_t alp = 0u;
    };

    GSPmodeState decodePmode(uint64_t pmode64)
    {
        return {
            (pmode64 & 0x1ull) != 0ull,
            (pmode64 & 0x2ull) != 0ull,
            ((pmode64 >> 5) & 0x1ull) != 0ull,
            ((pmode64 >> 6) & 0x1ull) != 0ull,
            ((pmode64 >> 7) & 0x1ull) != 0ull,
            static_cast<uint8_t>((pmode64 >> 8) & 0xFFu)};
    }

    struct GSSmode2State
    {
        bool interlaced = false;
        bool frameMode = true;
    };

    GSSmode2State decodeSMode2(uint64_t smode2)
    {
        return {(smode2 & 0x1ull) != 0ull, ((smode2 >> 1) & 0x1ull) != 0ull};
    }

    void applyFieldPresentation(std::vector<uint8_t> &pixels, uint32_t width, uint32_t height, bool oddField)
    {
        if (pixels.empty() || width == 0u || height < 2u)
            return;
        const std::vector<uint8_t> source = pixels;
        for (uint32_t y = 0; y < height; ++y)
        {
            uint32_t sourceY = ((y >> 1u) << 1u) + (oddField ? 1u : 0u);
            if (sourceY >= height)
                sourceY = height - 1u;
            std::memcpy(pixels.data() + y * kHostFrameWidth * 4u,
                        source.data() + sourceY * kHostFrameWidth * 4u,
                        width * 4u);
        }
    }

    void normalizePresentationAlpha(std::vector<uint8_t> &pixels, uint32_t width, uint32_t height)
    {
        for (uint32_t y = 0; y < height; ++y)
        {
            uint8_t *row = pixels.data() + y * kHostFrameWidth * 4u;
            for (uint32_t x = 0; x < width; ++x)
                row[x * 4u + 3u] = 255u;
        }
    }

    uint8_t blendPresentationChannel(uint8_t src, uint8_t dst, uint32_t factor)
    {
        const int delta = static_cast<int>(src) - static_cast<int>(dst);
        return GSInternal::clampU8(static_cast<int>(dst) + ((delta * static_cast<int>(factor)) / 255));
    }

    uint32_t countNonBlackPixels(const std::vector<uint8_t> &pixels, uint32_t width, uint32_t height)
    {
        uint32_t count = 0u;
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint8_t *row = pixels.data() + y * kHostFrameWidth * 4u;
            for (uint32_t x = 0; x < width; ++x)
            {
                if (row[x * 4u] != 0u || row[x * 4u + 1u] != 0u || row[x * 4u + 2u] != 0u)
                    ++count;
            }
        }
        return count;
    }
}

GSCpuBackend::GSCpuBackend()
{
    using namespace GSMem;
    static std::once_flag lookupTablesOnce;
    std::call_once(lookupTablesOnce, []()
                   { InitLookupTables(); });
    for (size_t i = 0; i < kPsmHandlerCount; ++i)
    {
        switch (i)
        {
        case GS_PSM_CT32:
            m_readVramFuncs[i] = ReadCT32;
            m_writeVramFuncs[i] = WriteCT32;
            break;
        case GS_PSM_CT24:
            m_readVramFuncs[i] = ReadCT24;
            m_writeVramFuncs[i] = WriteCT24;
            break;
        case GS_PSM_CT16:
            m_readVramFuncs[i] = ReadCT16;
            m_writeVramFuncs[i] = WriteCT16;
            break;
        case GS_PSM_CT16S:
            m_readVramFuncs[i] = ReadCT16S;
            m_writeVramFuncs[i] = WriteCT16S;
            break;
        case GS_PSM_T8:
            m_readVramFuncs[i] = ReadP8;
            m_writeVramFuncs[i] = WriteP8;
            break;
        case GS_PSM_T8H:
            m_readVramFuncs[i] = ReadP8H;
            m_writeVramFuncs[i] = WriteP8H;
            break;
        case GS_PSM_T4:
            m_readVramFuncs[i] = ReadP4;
            m_writeVramFuncs[i] = WriteP4;
            break;
        case GS_PSM_T4HH:
            m_readVramFuncs[i] = ReadP4HH;
            m_writeVramFuncs[i] = WriteP4HH;
            break;
        case GS_PSM_T4HL:
            m_readVramFuncs[i] = ReadP4HL;
            m_writeVramFuncs[i] = WriteP4HL;
            break;
        case GS_PSM_Z32:
            m_readVramFuncs[i] = ReadZ32;
            m_writeVramFuncs[i] = WriteZ32;
            break;
        case GS_PSM_Z24:
            m_readVramFuncs[i] = ReadZ24;
            m_writeVramFuncs[i] = WriteZ24;
            break;
        case GS_PSM_Z16:
            m_readVramFuncs[i] = ReadZ16;
            m_writeVramFuncs[i] = WriteZ16;
            break;
        case GS_PSM_Z16S:
            m_readVramFuncs[i] = ReadZ16S;
            m_writeVramFuncs[i] = WriteZ16S;
            break;
        default:
            m_readVramFuncs[i] = ReadNull;
            m_writeVramFuncs[i] = WriteNull;
            break;
        }
    }
    Reset();
}

void GSCpuBackend::Initialize(uint8_t *vram, uint32_t vramSize)
{
    if (vram && vramSize < GSMem::MEMORY_SIZE)
        throw std::invalid_argument("GS CPU backend requires at least 4 MiB of VRAM");

    std::lock_guard<std::mutex> lock(m_mutex);
    m_vram = vram;
    m_vramSize = vramSize;
    ResetUnlocked();
}

void GSCpuBackend::Reset()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ResetUnlocked();
}

void GSCpuBackend::ResetUnlocked()
{
    m_clut.fill(0u);
    m_clutCbp.fill(0u);
    m_texturePageCache.Invalidate();
    s_texCacheVramGen.fetch_add(1u, std::memory_order_release);
    s_texCacheClutGen.fetch_add(1u, std::memory_order_release);
    m_transfer = {};
    m_transfer.direction = 3u;
    m_transferState = {};
    m_transferState.direction = 3u;
    m_localToHostBuffer.clear();
    m_localToHostReadPos = 0u;
}

void GSCpuBackend::Submit(const GSPrimitiveBatch &batch)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram || batch.vertexCount == 0u)
        return;
    DrawPrimitive(batch);
}

void GSCpuBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram || (!isFourBitIndexedPsm(tex0.psm) && !isEightBitIndexedPsm(tex0.psm)))
        return;

    switch (tex0.cld)
    {
    case 0u:
    case 6u:
    case 7u:
        return;
    case 1u:
        break;
    case 2u:
        m_clutCbp[0] = tex0.cbp;
        break;
    case 3u:
        m_clutCbp[1] = tex0.cbp;
        break;
    case 4u:
        if (m_clutCbp[0] == tex0.cbp)
            return;
        m_clutCbp[0] = tex0.cbp;
        break;
    case 5u:
        if (m_clutCbp[1] == tex0.cbp)
            return;
        m_clutCbp[1] = tex0.cbp;
        break;
    default:
        return;
    }

    LoadClutUnlocked(tex0, texclut);
}

void GSCpuBackend::LoadClutUnlocked(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    const bool fourBit = isFourBitIndexedPsm(tex0.psm);
    const bool sixteenBit = tex0.cpsm == GS_PSM_CT16 || tex0.cpsm == GS_PSM_CT16S;
    const bool thirtyTwoBit = tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24;
    if (!sixteenBit && !thirtyTwoBit)
        return;

    const uint32_t entryCount = fourBit ? 16u : 256u;
    const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
    const uint32_t destinationBase = (static_cast<uint32_t>(tex0.csa) & csaMask) << 4u;

    const bool loadCsm1Suffix = tex0.csm == 0u && thirtyTwoBit && !fourBit;
    const uint32_t firstEntry = loadCsm1Suffix ? destinationBase : 0u;

    for (uint32_t entry = firstEntry; entry < entryCount; ++entry)
    {
        uint32_t sourceX = 0u;
        uint32_t sourceY = 0u;
        uint32_t sourceWidth = 1u;

        if (tex0.csm == 0u)
        {
            const uint32_t sourceIndex = swizzleClutIndexCSM1(entry);
            sourceX = sourceIndex & 0x0Fu;
            sourceY = sourceIndex >> 4u;
        }
        else
        {
            sourceWidth = texclut.cbw != 0u ? static_cast<uint32_t>(texclut.cbw) : 1u;
            sourceX = (static_cast<uint32_t>(texclut.cou) << 4u) + entry;
            sourceY = static_cast<uint32_t>(texclut.cov);
        }

        const uint32_t raw = ReadTextureVramUnlocked(tex0.cpsm, tex0.cbp, sourceWidth, sourceX, sourceY); 
        const uint32_t destination = (loadCsm1Suffix ? entry : destinationBase + entry) & (sixteenBit ? 0x1FFu : 0x0FFu);
        if (sixteenBit)
        {
            m_clut[destination] = static_cast<uint16_t>(raw);
        }
        else
        {
            m_clut[destination] = static_cast<uint16_t>(raw & 0xFFFFu);
            m_clut[destination + 256u] = static_cast<uint16_t>(raw >> 16u);
        }
    }
    s_texCacheClutGen.fetch_add(1u, std::memory_order_release);
}

void GSCpuBackend::Flush()
{
    // CPU backend is immediate. GPU backends may submit command buffers here.
}

void GSCpuBackend::TextureFlush()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_texturePageCache.Invalidate();
    s_texCacheVramGen.fetch_add(1u, std::memory_order_release);
}

void GSCpuBackend::Sync(GSSyncReason reason)
{
    if (reason == GSSyncReason::Finish)
    {
        s_gsFinishCount.fetch_add(1u, std::memory_order_relaxed);
    }
}

uint64_t ps2GsConsumeFinishCount()
{
    return s_gsFinishCount.exchange(0u, std::memory_order_relaxed);
}

void ps2GsNotifyFrameClear()
{
    s_gsFinishCount.fetch_add(1u, std::memory_order_relaxed);
}

uint32_t GSCpuBackend::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return ReadVramUnlocked(psm, base, bw, x, y);
}

uint32_t GSCpuBackend::ReadVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    if (!m_vram)
        return 0u;
    return m_readVramFuncs[psm & 0x3Fu](m_vram, base, bw, x, y);
}

uint32_t GSCpuBackend::ReadTextureVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y)
{
    if (!m_vram)
        return 0u;

    return GSMem::ReadTexture(m_texturePageCache, m_vram, psm, base, bw, x, y);
}

void GSCpuBackend::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    WriteVramUnlocked(psm, base, bw, x, y, value);
    s_texCacheVramGen.fetch_add(1u, std::memory_order_release);
}

void GSCpuBackend::WriteVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    if (!m_vram)
        return;
    m_writeVramFuncs[psm & 0x3Fu](m_vram, base, bw, x, y, value);
}

void GSCpuBackend::SnapshotVram(std::vector<uint8_t> &out) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram || m_vramSize == 0u)
    {
        out.clear();
        return;
    }
    out.resize(m_vramSize);
    std::memcpy(out.data(), m_vram, m_vramSize);
}

GSTransferSnapshot GSCpuBackend::GetTransferSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    GSTransferSnapshot result = m_transferState;
    result.localToHostPendingBytes = m_localToHostReadPos < m_localToHostBuffer.size()
                                         ? m_localToHostBuffer.size() - m_localToHostReadPos
                                         : 0u;
    return result;
}

void GSCpuBackend::DrawPrimitive(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const auto &ctx = state.context;
    {
        static uint32_t s_lastDrawFbp = 0xFFFFFFFFu;
        if (s_lastDrawFbp != ctx.frame.fbp)
        {
            s_lastDrawFbp = ctx.frame.fbp;
            s_texCacheVramGen.fetch_add(1u, std::memory_order_release);
        }
    }
    PS2_IF_AGRESSIVE_LOGS({
        const uint32_t primitiveIndex = s_debugPrimitiveCount.fetch_add(1u, std::memory_order_relaxed);
        if (primitiveIndex < 64u)
        {
            std::cout << "[gs:prim] idx=" << primitiveIndex
                      << " type=" << static_cast<uint32_t>(state.prim.type)
                      << " tme=" << static_cast<uint32_t>(state.prim.tme)
                      << " abe=" << static_cast<uint32_t>(state.prim.abe)
                      << " fst=" << static_cast<uint32_t>(state.prim.fst)
                      << " ctxt=" << static_cast<uint32_t>(state.prim.ctxt)
                      << " fbp=" << ctx.frame.fbp
                      << " fbw=" << ctx.frame.fbw
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.frame.psm) << std::dec
                      << " tex0=("
                      << "tbp0=" << ctx.tex0.tbp0
                      << " tbw=" << static_cast<uint32_t>(ctx.tex0.tbw)
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.psm) << std::dec
                      << " tw=" << static_cast<uint32_t>(ctx.tex0.tw)
                      << " th=" << static_cast<uint32_t>(ctx.tex0.th)
                      << " tcc=" << static_cast<uint32_t>(ctx.tex0.tcc)
                      << " tfx=" << static_cast<uint32_t>(ctx.tex0.tfx)
                      << " cbp=" << ctx.tex0.cbp
                      << " cpsm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.cpsm) << std::dec
                      << " csm=" << static_cast<uint32_t>(ctx.tex0.csm)
                      << " csa=" << static_cast<uint32_t>(ctx.tex0.csa)
                      << ")"
                      << " texclut=("
                      << "cbw=" << static_cast<uint32_t>(state.texclut.cbw)
                      << " cou=" << static_cast<uint32_t>(state.texclut.cou)
                      << " cov=" << state.texclut.cov
                      << ")"
                      << " ofx=" << (ctx.xyoffset.ofx >> 4)
                      << " ofy=" << (ctx.xyoffset.ofy >> 4)
                      << " scissor=(" << ctx.scissor.x0
                      << "," << ctx.scissor.y0
                      << ")-(" << ctx.scissor.x1
                      << "," << ctx.scissor.y1 << ")"
                      << " test=0x" << std::hex << ctx.test
                      << " alpha=0x" << ctx.alpha
                      << std::dec
                      << " v0=(" << batch.vertices[0].x << "," << batch.vertices[0].y << ")"
                      << " uv0=(" << (batch.vertices[0].u >> 4) << "," << (batch.vertices[0].v >> 4) << ")"
                      << " stq0=(" << batch.vertices[0].s << "," << batch.vertices[0].t << "," << batch.vertices[0].q << ")"
                      << " v1=(" << batch.vertices[1].x << "," << batch.vertices[1].y << ")"
                      << " uv1=(" << (batch.vertices[1].u >> 4) << "," << (batch.vertices[1].v >> 4) << ")"
                      << " stq1=(" << batch.vertices[1].s << "," << batch.vertices[1].t << "," << batch.vertices[1].q << ")"
                      << " v2=(" << batch.vertices[2].x << "," << batch.vertices[2].y << ")"
                      << " uv2=(" << (batch.vertices[2].u >> 4) << "," << (batch.vertices[2].v >> 4) << ")"
                      << " stq2=(" << batch.vertices[2].s << "," << batch.vertices[2].t << "," << batch.vertices[2].q << ")"
                      << " rgba0=(" << static_cast<uint32_t>(batch.vertices[0].r) << ","
                      << static_cast<uint32_t>(batch.vertices[0].g) << ","
                      << static_cast<uint32_t>(batch.vertices[0].b) << ","
                      << static_cast<uint32_t>(batch.vertices[0].a) << ")"
                      << " rgba1=(" << static_cast<uint32_t>(batch.vertices[1].r) << ","
                      << static_cast<uint32_t>(batch.vertices[1].g) << ","
                      << static_cast<uint32_t>(batch.vertices[1].b) << ","
                      << static_cast<uint32_t>(batch.vertices[1].a) << ")"
                      << " rgba2=(" << static_cast<uint32_t>(batch.vertices[2].r) << ","
                      << static_cast<uint32_t>(batch.vertices[2].g) << ","
                      << static_cast<uint32_t>(batch.vertices[2].b) << ","
                      << static_cast<uint32_t>(batch.vertices[2].a) << ")"
                      << std::endl;
        }
    });

    {
        static const bool traceDialogPrims = std::getenv("PS2X_TRACE_DIALOG_PRIMS") != nullptr;
        static uint32_t totalPrims = 0u;
        static uint32_t logged = 0u;
        ++totalPrims;
        if (traceDialogPrims && totalPrims >= 1580u &&
            !(state.prim.type == 6u && ctx.tex0.tbp0 == 8960u) && logged < 80u)
        {
            ++logged;
            const uint32_t firstTexel = state.prim.tme
                                            ? SampleTexture(state,
                                                            batch.vertices[0].s,
                                                            batch.vertices[0].t,
                                                            batch.vertices[0].q,
                                                            batch.vertices[0].u,
                                                            batch.vertices[0].v)
                                            : 0u;
            const uint32_t rawIdx = state.prim.tme
                                        ? ReadTextureVramUnlocked(ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw,
                                                                  batch.vertices[0].u >> 4, batch.vertices[0].v >> 4)
                                        : 0u;
            std::fprintf(stderr,
                         "[dialog-prim] n=%u type=%u ctxt=%u tme=%u abe=%u fst=%u fbp=%u fbw=%u psm=0x%x "
                         "tbp0=%u tbw=%u tpsm=0x%x tw=%u th=%u tcc=%u tfx=%u cbp=%u cpsm=0x%x "
                         "csm=%u csa=%u clamp=0x%llx ofx=%d ofy=%d scissor=(%d,%d)-(%d,%d) test=0x%llx "
                         "alpha=0x%llx v0=(%.1f,%.1f) v1=(%.1f,%.1f) uv0=(%u,%u) uv1=(%u,%u) "
                         "rgba1=(%u,%u,%u,%u) rawIdx=0x%x texel=0x%08x\n",
                         totalPrims,
                         static_cast<uint32_t>(state.prim.type),
                         static_cast<uint32_t>(state.prim.ctxt),
                         static_cast<uint32_t>(state.prim.tme),
                         static_cast<uint32_t>(state.prim.abe),
                         static_cast<uint32_t>(state.prim.fst),
                         ctx.frame.fbp, ctx.frame.fbw, static_cast<uint32_t>(ctx.frame.psm),
                         ctx.tex0.tbp0, static_cast<uint32_t>(ctx.tex0.tbw),
                         static_cast<uint32_t>(ctx.tex0.psm),
                         static_cast<uint32_t>(ctx.tex0.tw),
                         static_cast<uint32_t>(ctx.tex0.th),
                         static_cast<uint32_t>(ctx.tex0.tcc),
                         static_cast<uint32_t>(ctx.tex0.tfx),
                         ctx.tex0.cbp, static_cast<uint32_t>(ctx.tex0.cpsm),
                         static_cast<uint32_t>(ctx.tex0.csm),
                         static_cast<uint32_t>(ctx.tex0.csa),
                         static_cast<unsigned long long>(ctx.clamp),
                         ctx.xyoffset.ofx >> 4, ctx.xyoffset.ofy >> 4,
                         ctx.scissor.x0, ctx.scissor.y0, ctx.scissor.x1, ctx.scissor.y1,
                         static_cast<unsigned long long>(ctx.test),
                         static_cast<unsigned long long>(ctx.alpha),
                         batch.vertices[0].x, batch.vertices[0].y,
                         batch.vertices[1].x, batch.vertices[1].y,
                         batch.vertices[0].u >> 4, batch.vertices[0].v >> 4,
                         batch.vertices[1].u >> 4, batch.vertices[1].v >> 4,
                         static_cast<uint32_t>(batch.vertices[1].r),
                         static_cast<uint32_t>(batch.vertices[1].g),
                         static_cast<uint32_t>(batch.vertices[1].b),
                         static_cast<uint32_t>(batch.vertices[1].a),
                         rawIdx,
                         firstTexel);
        }
    }

    PS2_IF_AGRESSIVE_LOGS({
        if ((state.prim.ctxt != 0u || ctx.frame.fbp == 150u) &&
            s_debugContext1PrimitiveCount.fetch_add(1u, std::memory_order_relaxed) < 32u)
        {
            std::cout << "[gs:copy-prim]"
                      << " type=" << static_cast<uint32_t>(state.prim.type)
                      << " tme=" << static_cast<uint32_t>(state.prim.tme)
                      << " abe=" << static_cast<uint32_t>(state.prim.abe)
                      << " fst=" << static_cast<uint32_t>(state.prim.fst)
                      << " ctxt=" << static_cast<uint32_t>(state.prim.ctxt)
                      << " fbp=" << ctx.frame.fbp
                      << " fbw=" << ctx.frame.fbw
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.frame.psm) << std::dec
                      << " tex0=("
                      << "tbp0=" << ctx.tex0.tbp0
                      << " tbw=" << static_cast<uint32_t>(ctx.tex0.tbw)
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.psm) << std::dec
                      << " tcc=" << static_cast<uint32_t>(ctx.tex0.tcc)
                      << " tfx=" << static_cast<uint32_t>(ctx.tex0.tfx)
                      << " cbp=" << ctx.tex0.cbp
                      << " cpsm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.cpsm) << std::dec
                      << " csm=" << static_cast<uint32_t>(ctx.tex0.csm)
                      << " csa=" << static_cast<uint32_t>(ctx.tex0.csa)
                      << ")"
                      << " texclut=("
                      << "cbw=" << static_cast<uint32_t>(state.texclut.cbw)
                      << " cou=" << static_cast<uint32_t>(state.texclut.cou)
                      << " cov=" << state.texclut.cov
                      << ")"
                      << " ofx=" << (ctx.xyoffset.ofx >> 4)
                      << " ofy=" << (ctx.xyoffset.ofy >> 4)
                      << " scissor=(" << ctx.scissor.x0
                      << "," << ctx.scissor.y0
                      << ")-(" << ctx.scissor.x1
                      << "," << ctx.scissor.y1 << ")"
                      << " test=0x" << std::hex << ctx.test
                      << " alpha=0x" << ctx.alpha
                      << std::dec << std::endl;
        }
    });

    switch (state.prim.type)
    {
    case GS_PRIM_SPRITE:
        DrawSprite(batch);
        break;
    case GS_PRIM_TRIANGLE:
    case GS_PRIM_TRISTRIP:
    case GS_PRIM_TRIFAN:
        DrawTriangle(batch);
        break;
    case GS_PRIM_LINE:
    case GS_PRIM_LINESTRIP:
        DrawLine(batch);
        break;
    case GS_PRIM_POINT:
    {
        const GSVertex &v = batch.vertices[0];
        const auto &ctx = state.context;
        int px = static_cast<int>(v.x) - (ctx.xyoffset.ofx >> 4);
        int py = static_cast<int>(v.y) - (ctx.xyoffset.ofy >> 4);
        WritePixel(state, px, py, static_cast<u32>(v.z), v.r, v.g, v.b, v.a, v.fog);
        break;
    }
    default:
        break;
    }
}

void GSCpuBackend::WritePixel(const GSDrawState &state, int x, int y, int z, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t fog)
{
    const auto &ctx = state.context;
    if (x < ctx.scissor.x0 || x > ctx.scissor.x1 || y < ctx.scissor.y0 || y > ctx.scissor.y1)
        return;

    if (state.prim.fge)
    {
        const uint32_t inverseFog = 255u - fog;
        auto applyFog = [&](uint8_t input, uint8_t fogColor) -> uint8_t
        {
            return static_cast<uint8_t>(((static_cast<uint32_t>(fog) * input) >> 8) + ((inverseFog * fogColor) >> 8));
        };

        r = applyFog(r, state.fogR);
        g = applyFog(g, state.fogG);
        b = applyFog(b, state.fogB);
    }

    const u32 fbp = GSInternal::framePageBaseToBlock(ctx.frame.fbp);
    const u32 fbw = std::max<u32>(ctx.frame.fbw, 1u);
    const u32 fpsm = ctx.frame.psm;
    const u32 zbp = GSInternal::framePageBaseToBlock(ctx.zbuf.zbp);
    const u32 zpsm = ctx.zbuf.psm;

    const PixelWriteMask writeMask = classifyAlphaTest(ctx.test, a, static_cast<uint8_t>(fpsm));
    if (!writeMask.writesAnything())
    {
        return;
    }

    const u32 maskedZ = maskZForPsm(static_cast<u32>(z), zpsm);
    const uint32_t ztestMethod = static_cast<uint32_t>((ctx.test >> 17) & 3u);
    bool zpass = false;
    switch (ztestMethod)
    {
    case 0:
        zpass = false;
        break;
    case 1:
        zpass = true;
        break;
    case 2:
        zpass = maskedZ >= ReadVramUnlocked(zpsm, zbp, fbw, x, y);
        break;
    case 3:
        zpass = maskedZ > ReadVramUnlocked(zpsm, zbp, fbw, x, y);
        break;
    }

    if (!zpass)
    {
        return;
    }

    const bool alphaBlendEnabled = state.prim.abe;
    const bool preserveDestinationAlpha = writeMask.writeRgb && !writeMask.writeAlpha && fpsm == GS_PSM_CT32;
    const bool destinationAlphaTestNeedsRead = ((ctx.test >> 14) & 0x1u) != 0u && (fpsm == GS_PSM_CT32 || fpsm == GS_PSM_CT16 || fpsm == GS_PSM_CT16S);

    // small optimization, avoid reading the framebuffer for simple draws
    // TODO: only one address lookup for rmw
    const bool frmw = destinationAlphaTestNeedsRead || (writeMask.writesFramebuffer() && ((ctx.frame.fbmsk != 0) || alphaBlendEnabled || preserveDestinationAlpha));

    u32 rawFramebufferPixel = 0;
    u32 fbrgba = 0;
    if (frmw)
    {
        rawFramebufferPixel = ReadVramUnlocked(fpsm, fbp, fbw, x, y);
        fbrgba = rawFramebufferPixel;

        if (bitsPerPixel(fpsm) == 16)
        {
            fbrgba = Rgba5551ToRgba8888(fbrgba);
        }
        else if (fpsm == GS_PSM_CT24)
        {
            // The GS supplies 0x80 as destination alpha for RGB24 blending.
            fbrgba |= 0x80000000u;
        }
    }

    if (!passesDestinationAlphaTest(ctx.test, static_cast<uint8_t>(fpsm), rawFramebufferPixel))
    {
        return;
    }

    if (writeMask.writesFramebuffer())
    {
        const u8 srcR = r;
        const u8 srcG = g;
        const u8 srcB = b;

        if (state.prim.abe)
        {
            uint8_t dr = fbrgba & 0xFF;
            uint8_t dg = (fbrgba >> 8) & 0xFF;
            uint8_t db = (fbrgba >> 16) & 0xFF;
            uint8_t da = (fbrgba >> 24) & 0xFF;

            // PABE disables alpha blending when the source alpha MSB is clear.
            if (!(state.pabe && (a & 0x80u) == 0u))
            {
                uint64_t alphaReg = ctx.alpha;
                uint8_t asel = alphaReg & 3;
                uint8_t bsel = (alphaReg >> 2) & 3;
                uint8_t csel = (alphaReg >> 4) & 3;
                uint8_t dsel = (alphaReg >> 6) & 3;
                uint8_t fix = static_cast<uint8_t>((alphaReg >> 32) & 0xFF);

                auto pickRGB = [&](uint8_t sel, int cs, int cd) -> int
                {
                    if (sel == 0)
                        return cs;
                    if (sel == 1)
                        return cd;
                    return 0;
                };
                int cAlpha = (csel == 0) ? a : (csel == 1) ? da
                                                           : fix;

                r = clampU8(((pickRGB(asel, r, dr) - pickRGB(bsel, r, dr)) * cAlpha >> 7) + pickRGB(dsel, r, dr));
                g = clampU8(((pickRGB(asel, g, dg) - pickRGB(bsel, g, dg)) * cAlpha >> 7) + pickRGB(dsel, g, dg));
                b = clampU8(((pickRGB(asel, b, db) - pickRGB(bsel, b, db)) * cAlpha >> 7) + pickRGB(dsel, b, db));
            }
            else
            {
                r = srcR;
                g = srcG;
                b = srcB;
            }
        }

        if (writeMask.writeAlpha && (ctx.fba & 0x1ull) != 0ull && ctx.frame.psm != GS_PSM_CT24)
        {
            a = static_cast<uint8_t>(a | 0x80u);
        }

        u32 pixel = pack32(r, g, b, a);

        if (ctx.frame.fbmsk != 0)
        {
            pixel = (pixel & ~ctx.frame.fbmsk) | (fbrgba & ctx.frame.fbmsk);
        }

        if (preserveDestinationAlpha)
        {
            pixel = (pixel & 0x00FFFFFFu) | (fbrgba & 0xFF000000u);
        }

        // format conversion
        if (bitsPerPixel(fpsm) == 16)
        {
            pixel = Rgba8888ToRgba5551(pixel);
        }

        WriteVramUnlocked(fpsm, fbp, fbw, x, y, pixel);
    }

    if (writeMask.writeDepth && !ctx.zbuf.zmask)
    {
        WriteVramUnlocked(zpsm, zbp, fbw, x, y, maskedZ);
    }
}

uint32_t GSCpuBackend::LookupCLUT(const GSDrawState &state,
                                  uint8_t index,
                                  uint8_t cpsm,
                                  uint8_t csm,
                                  uint8_t csa,
                                  uint8_t sourcePsm)
{
    const bool sixteenBit = cpsm == GS_PSM_CT16 || cpsm == GS_PSM_CT16S;
    const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
    const uint32_t clutBase = (static_cast<uint32_t>(csa) & csaMask) << 4u;
    const uint32_t sourceIndex = isFourBitIndexedPsm(sourcePsm)
                                     ? (static_cast<uint32_t>(index) & 0x0Fu)
                                     : static_cast<uint32_t>(index);

    uint32_t clutIndex = (clutBase + sourceIndex) & (sixteenBit ? 0x1FFu : 0x0FFu);
    if (!sixteenBit && csm == 0u && isEightBitIndexedPsm(sourcePsm))
    {
        const uint32_t block = std::min((sourceIndex & 0xF0u) + clutBase, 240u);
        clutIndex = block + (sourceIndex & 0x0Fu);
    }

    switch (cpsm)
    {
    case GS_PSM_CT32:
    {
        const uint32_t raw = static_cast<uint32_t>(m_clut[clutIndex]) | (static_cast<uint32_t>(m_clut[clutIndex + 256u]) << 16u);
        return applyTexa(state.texa, cpsm, raw);
    }
    case GS_PSM_CT24:
    {
        const uint32_t raw = static_cast<uint32_t>(m_clut[clutIndex]) | (static_cast<uint32_t>(m_clut[clutIndex + 256u]) << 16u);
        return applyTexa(state.texa, cpsm, raw & 0x00FFFFFFu);
    }
    case GS_PSM_CT16:
    case GS_PSM_CT16S:
        return applyTexa(state.texa, cpsm, Rgba5551ToRgba8888(m_clut[clutIndex]));
    default:
        break;
    }

    return 0xFFFF00FFu;
}

uint32_t GSCpuBackend::SampleTexture(const GSDrawState &state, float s, float t, float q, uint16_t u, uint16_t v)
{
    const auto &ctx = state.context;
    const auto &tex = ctx.tex0;

    const int texW = state.textureWidth;
    const int texH = state.textureHeight;
    const uint64_t clamp = ctx.clamp;
    const uint8_t wrapU = static_cast<uint8_t>(clamp & 0x3u);
    const uint8_t wrapV = static_cast<uint8_t>((clamp >> 2) & 0x3u);
    const uint16_t minU = static_cast<uint16_t>((clamp >> 4) & 0x3FFu);
    const uint16_t maxU = static_cast<uint16_t>((clamp >> 14) & 0x3FFu);
    const uint16_t minV = static_cast<uint16_t>((clamp >> 24) & 0x3FFu);
    const uint16_t maxV = static_cast<uint16_t>((clamp >> 34) & 0x3FFu);

    float texUf, texVf;
    if (state.prim.fst)
    {
        texUf = static_cast<float>(u) / 16.0f;
        texVf = static_cast<float>(v) / 16.0f;
    }
    else
    {
        const float invQ = 1.0f / fabsQ(q);
        texUf = s * invQ * static_cast<float>(texW);
        texVf = t * invQ * static_cast<float>(texH);
    }

    auto samplePoint = [&](int sampleU, int sampleV) -> uint32_t
    {
        sampleU = wrapTextureCoordinate(sampleU, texW, wrapU, minU, maxU);
        sampleV = wrapTextureCoordinate(sampleV, texH, wrapV, minV, maxV);

        u32 out = ReadTextureVramUnlocked(tex.psm, tex.tbp0, tex.tbw, sampleU, sampleV);

        switch (tex.psm)
        {
        case GS_PSM_CT32:
        case GS_PSM_Z32:
        case GS_PSM_CT24:
        case GS_PSM_Z24:
            return applyTexa(state.texa, tex.psm, out);
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return applyTexa(state.texa, tex.psm, Rgba5551ToRgba8888(out));
        case GS_PSM_T8:
        case GS_PSM_T8H:
        case GS_PSM_T4:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
            return LookupCLUT(state, static_cast<u8>(out), tex.cpsm, tex.csm, tex.csa, tex.psm);
        }

        return 0xFFFF00FFu;
    };

    if (!state.linearFilter)
    {
        return samplePoint(static_cast<int>(texUf), static_cast<int>(texVf));
    }

    const float sampleU = texUf - 0.5f;
    const float sampleV = texVf - 0.5f;
    const int u0 = static_cast<int>(std::floor(sampleU));
    const int v0 = static_cast<int>(std::floor(sampleV));
    const int u1 = u0 + 1;
    const int v1 = v0 + 1;
    const float fx = sampleU - static_cast<float>(u0);
    const float fy = sampleV - static_cast<float>(v0);

    const uint32_t c00 = samplePoint(u0, v0);
    const uint32_t c10 = samplePoint(u1, v0);
    const uint32_t c01 = samplePoint(u0, v1);
    const uint32_t c11 = samplePoint(u1, v1);

    const uint8_t r = lerpChannel(static_cast<uint8_t>(c00 & 0xFFu),
                                  static_cast<uint8_t>(c10 & 0xFFu),
                                  static_cast<uint8_t>(c01 & 0xFFu),
                                  static_cast<uint8_t>(c11 & 0xFFu),
                                  fx, fy);
    const uint8_t g = lerpChannel(static_cast<uint8_t>((c00 >> 8) & 0xFFu),
                                  static_cast<uint8_t>((c10 >> 8) & 0xFFu),
                                  static_cast<uint8_t>((c01 >> 8) & 0xFFu),
                                  static_cast<uint8_t>((c11 >> 8) & 0xFFu),
                                  fx, fy);
    const uint8_t b = lerpChannel(static_cast<uint8_t>((c00 >> 16) & 0xFFu),
                                  static_cast<uint8_t>((c10 >> 16) & 0xFFu),
                                  static_cast<uint8_t>((c01 >> 16) & 0xFFu),
                                  static_cast<uint8_t>((c11 >> 16) & 0xFFu),
                                  fx, fy);
    const uint8_t a = lerpChannel(static_cast<uint8_t>((c00 >> 24) & 0xFFu),
                                  static_cast<uint8_t>((c10 >> 24) & 0xFFu),
                                  static_cast<uint8_t>((c01 >> 24) & 0xFFu),
                                  static_cast<uint8_t>((c11 >> 24) & 0xFFu),
                                  fx, fy);

    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

void GSCpuBackend::DrawSprite(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const auto &ctx = state.context;

    int ofx = ctx.xyoffset.ofx >> 4;
    int ofy = ctx.xyoffset.ofy >> 4;

    int x0 = static_cast<int>(v0.x) - ofx;
    int y0 = static_cast<int>(v0.y) - ofy;
    int x1 = static_cast<int>(v1.x) - ofx;
    int y1 = static_cast<int>(v1.y) - ofy;
    u32 z1 = static_cast<u32>(v1.z);

    if (x0 > x1)
        std::swap(x0, x1);
    if (y0 > y1)
        std::swap(y0, y1);

    const int unclippedX0 = x0;
    const int unclippedY0 = y0;
    const int spanX = std::max(1, x1 - x0);
    const int spanY = std::max(1, y1 - y0);
    const int unclippedX1 = unclippedX0 + spanX - 1;
    const int unclippedY1 = unclippedY0 + spanY - 1;

    // If the sprite rectangle is fully outside scissor, nothing should render.
    if (unclippedX1 < ctx.scissor.x0 || unclippedX0 > ctx.scissor.x1 ||
        unclippedY1 < ctx.scissor.y0 || unclippedY0 > ctx.scissor.y1)
        return;

    const int drawX0 = clampInt(unclippedX0, ctx.scissor.x0, ctx.scissor.x1);
    const int drawY0 = clampInt(unclippedY0, ctx.scissor.y0, ctx.scissor.y1);
    const int drawX1 = clampInt(unclippedX1, ctx.scissor.x0, ctx.scissor.x1);
    const int drawY1 = clampInt(unclippedY1, ctx.scissor.y0, ctx.scissor.y1);

    const uint32_t ztestMethod = static_cast<uint32_t>((ctx.test >> 17) & 3u);
    if (ztestMethod == 0u)
        return;
    if (!state.prim.tme && !ctx.zbuf.zmask &&
        (drawX1 - drawX0 + 1) >= 512 && (drawY1 - drawY0 + 1) >= 400)
    {
        s_gsFinishCount.fetch_add(1u, std::memory_order_relaxed);
    }

    uint8_t r = v1.r, g = v1.g, b = v1.b, a = v1.a;

    if (state.prim.tme)
    {
        const auto &tex = ctx.tex0;
        const int texW = state.textureWidth;
        const int texH = state.textureHeight;

        float u0f, v0f, u1f, v1f;
        if (state.prim.fst)
        {
            u0f = static_cast<float>(v0.u >> 4);
            v0f = static_cast<float>(v0.v >> 4);
            u1f = static_cast<float>(v1.u >> 4);
            v1f = static_cast<float>(v1.v >> 4);
        }
        else
        {
            const float q0 = fabsQ(v0.q);
            const float q1 = fabsQ(v1.q);
            u0f = (v0.s / q0) * static_cast<float>(texW);
            v0f = (v0.t / q0) * static_cast<float>(texH);
            u1f = (v1.s / q1) * static_cast<float>(texW);
            v1f = (v1.t / q1) * static_cast<float>(texH);
        }

        const float spriteW = std::max(1.0f, static_cast<float>(spanX));
        const float spriteH = std::max(1.0f, static_cast<float>(spanY));
        const float invSpriteW = 1.0f / spriteW;
        const float invSpriteH = 1.0f / spriteH;
        const float du_dx = (u1f - u0f) * invSpriteW;
        const float startTx = (static_cast<float>(drawX0 - unclippedX0) + 0.5f) * invSpriteW;
        const float startTexUf = u0f + (u1f - u0f) * startTx;

        const uint32_t *texPixels = getOrDecodeTexture(m_vram, m_texturePageCache, m_clut, state);
        const uint64_t clampReg = ctx.clamp;
        const uint8_t wrapU = static_cast<uint8_t>(clampReg & 0x3u);
        const uint8_t wrapV = static_cast<uint8_t>((clampReg >> 2) & 0x3u);
        const uint16_t minU = static_cast<uint16_t>((clampReg >> 4) & 0x3FFu);
        const uint16_t maxU = static_cast<uint16_t>((clampReg >> 14) & 0x3FFu);
        const uint16_t minV = static_cast<uint16_t>((clampReg >> 24) & 0x3FFu);
        const uint16_t maxV = static_cast<uint16_t>((clampReg >> 34) & 0x3FFu);
        const bool linear = state.linearFilter;

        for (int y = drawY0; y <= drawY1; ++y)
        {
            const float ty = (static_cast<float>(y - unclippedY0) + 0.5f) * invSpriteH;
            const float texVf = v0f + (v1f - v0f) * ty;
            float texUf = startTexUf;

            for (int x = drawX0; x <= drawX1; ++x, texUf += du_dx)
            {
                uint32_t texel = 0xFFFF00FFu;
                if (texPixels)
                {
                    if (state.prim.fst)
                    {
                        const int fixedU = clampInt(static_cast<int>((texUf * 16.0f) + 0.5f), 0, 0xFFFF);
                        const int fixedV = clampInt(static_cast<int>((texVf * 16.0f) + 0.5f), 0, 0xFFFF);
                        texel = sampleDecodedTexel(texPixels, texW, texH, wrapU, wrapV, minU, maxU, minV, maxV,
                                                   static_cast<float>(fixedU) * (1.0f / 16.0f),
                                                   static_cast<float>(fixedV) * (1.0f / 16.0f),
                                                   linear);
                    }
                    else
                    {
                        texel = sampleDecodedTexel(texPixels, texW, texH, wrapU, wrapV, minU, maxU, minV, maxV,
                                                   texUf, texVf, linear);
                    }
                }
                else if (state.prim.fst)
                {
                    const int fixedU = static_cast<int>((texUf * 16.0f) + 0.5f);
                    const int fixedV = static_cast<int>((texVf * 16.0f) + 0.5f);
                    const uint16_t sampleU = static_cast<uint16_t>(clampInt(fixedU, 0, 0xFFFF));
                    const uint16_t sampleV = static_cast<uint16_t>(clampInt(fixedV, 0, 0xFFFF));
                    texel = SampleTexture(state, 0.0f, 0.0f, 1.0f, sampleU, sampleV);
                }
                else
                {
                    texel = SampleTexture(state, texUf / static_cast<float>(texW), texVf / static_cast<float>(texH), 1.0f, 0u, 0u);
                }

                uint8_t tr = static_cast<uint8_t>(texel & 0xFF);
                uint8_t tg = static_cast<uint8_t>((texel >> 8) & 0xFF);
                uint8_t tb = static_cast<uint8_t>((texel >> 16) & 0xFF);
                uint8_t ta = static_cast<uint8_t>((texel >> 24) & 0xFF);

                const TextureCombineResult color = combineTexture(tex, r, g, b, a, tr, tg, tb, ta);
                WritePixel(state, x, y, z1, color.r, color.g, color.b, color.a, v1.fog);
            }
        }
    }
    else
    {
        for (int y = drawY0; y <= drawY1; ++y)
            for (int x = drawX0; x <= drawX1; ++x)
                WritePixel(state, x, y, z1, r, g, b, a, v1.fog);
    }
}

void GSCpuBackend::DrawTriangle(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const GSVertex &v2 = batch.vertices[2];
    const auto &ctx = state.context;

    const uint32_t ztestMethod = static_cast<uint32_t>((ctx.test >> 17) & 3u);
    if (ztestMethod == 0u)
        return;

    // Reject perspective triangles with vertices behind the camera (q <= 0)
    // and 16-bit Z-buffer near-plane overflow triangles (z > 65535) that
    // were not clipped by VU1 and would wrap screen coordinates/depth.
    if (!state.prim.fst && (v0.q <= 0.0f || v1.q <= 0.0f || v2.q <= 0.0f))
        return;

    if ((ctx.zbuf.psm == GS_PSM_Z16 || ctx.zbuf.psm == GS_PSM_Z16S) &&
        (v0.z > 65535.0f || v1.z > 65535.0f || v2.z > 65535.0f))
        return;

    const int ofx = ctx.xyoffset.ofx >> 4;
    const int ofy = ctx.xyoffset.ofy >> 4;

    const float fx0 = v0.x - static_cast<float>(ofx);
    const float fy0 = v0.y - static_cast<float>(ofy);
    const float fx1 = v1.x - static_cast<float>(ofx);
    const float fy1 = v1.y - static_cast<float>(ofy);
    const float fx2 = v2.x - static_cast<float>(ofx);
    const float fy2 = v2.y - static_cast<float>(ofy);

    int minX = static_cast<int>(std::floor(std::min({fx0, fx1, fx2})));
    int maxX = static_cast<int>(std::ceil(std::max({fx0, fx1, fx2})));
    int minY = static_cast<int>(std::floor(std::min({fy0, fy1, fy2})));
    int maxY = static_cast<int>(std::ceil(std::max({fy0, fy1, fy2})));

    if ((maxX - minX) >= 2048 || (maxY - minY) >= 2048)
        return;

    minX = clampInt(minX, ctx.scissor.x0, ctx.scissor.x1);
    maxX = clampInt(maxX, ctx.scissor.x0, ctx.scissor.x1);
    minY = clampInt(minY, ctx.scissor.y0, ctx.scissor.y1);
    maxY = clampInt(maxY, ctx.scissor.y0, ctx.scissor.y1);
    if (minX > maxX || minY > maxY)
        return;

    const float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
    if (std::fabs(denom) < 0.001f)
        return;

    const float winding = (denom < 0.0f) ? -1.0f : 1.0f;
    const float invAbsDenom = 1.0f / std::fabs(denom);
    const float scale = winding * invAbsDenom;
    constexpr float kEdgeEpsilon = 1.0e-4f;

    const float dw0_dx = (fy1 - fy2) * scale;
    const float dw0_dy = (fx2 - fx1) * scale;
    const float dw1_dx = (fy2 - fy0) * scale;
    const float dw1_dy = (fx0 - fx2) * scale;

    const float startPx = static_cast<float>(minX) + 0.5f;
    const float startPy = static_cast<float>(minY) + 0.5f;
    float rowW0 = ((fy1 - fy2) * (startPx - fx2) + (fx2 - fx1) * (startPy - fy2)) * scale;
    float rowW1 = ((fy2 - fy0) * (startPx - fx2) + (fx0 - fx2) * (startPy - fy2)) * scale;

    const u32 fbp = GSInternal::framePageBaseToBlock(ctx.frame.fbp);
    const u32 fbw = std::max<u32>(ctx.frame.fbw, 1u);
    const u32 fpsm = ctx.frame.psm;
    const u32 zbp = GSInternal::framePageBaseToBlock(ctx.zbuf.zbp);
    const u32 zpsm = ctx.zbuf.psm;
    const auto readZFn = m_readVramFuncs[zpsm & 0x3Fu];
    const auto writeZFn = m_writeVramFuncs[zpsm & 0x3Fu];
    const auto readColorFn = m_readVramFuncs[fpsm & 0x3Fu];
    const auto writeColorFn = m_writeVramFuncs[fpsm & 0x3Fu];
    const bool is16BitColor = bitsPerPixel(fpsm) == 16;
    const bool writeDepthEnabled = !ctx.zbuf.zmask;

    const auto &tex = ctx.tex0;
    const int texW = state.textureWidth;
    const int texH = state.textureHeight;
    const uint32_t *texPixels = state.prim.tme ? getOrDecodeTexture(m_vram, m_texturePageCache, m_clut, state) : nullptr;
    const uint64_t clampReg = ctx.clamp;
    const uint8_t wrapU = static_cast<uint8_t>(clampReg & 0x3u);
    const uint8_t wrapV = static_cast<uint8_t>((clampReg >> 2) & 0x3u);
    const uint16_t minU = static_cast<uint16_t>((clampReg >> 4) & 0x3FFu);
    const uint16_t maxU = static_cast<uint16_t>((clampReg >> 14) & 0x3FFu);
    const uint16_t minV = static_cast<uint16_t>((clampReg >> 24) & 0x3FFu);
    const uint16_t maxV = static_cast<uint16_t>((clampReg >> 34) & 0x3FFu);
    const bool linear = state.linearFilter;
    const bool alphaBlendEnabled = state.prim.abe;
    const bool destinationAlphaTestEnabled = ((ctx.test >> 14) & 0x1u) != 0u &&
                                             (fpsm == GS_PSM_CT32 || fpsm == GS_PSM_CT16 || fpsm == GS_PSM_CT16S);
    const bool fbaEnabled = (ctx.fba & 0x1ull) != 0ull && fpsm != GS_PSM_CT24;
    const uint64_t alphaReg = ctx.alpha;
    const uint8_t asel = alphaReg & 3;
    const uint8_t bsel = (alphaReg >> 2) & 3;
    const uint8_t csel = (alphaReg >> 4) & 3;
    const uint8_t dsel = (alphaReg >> 6) & 3;
    const uint8_t alphaFix = static_cast<uint8_t>((alphaReg >> 32) & 0xFF);

    const double dz_d0 = static_cast<double>(v0.z) - static_cast<double>(v2.z);
    const double dz_d1 = static_cast<double>(v1.z) - static_cast<double>(v2.z);
    const double dz_dx = dz_d0 * dw0_dx + dz_d1 * dw1_dx;
    const double dz_dy = dz_d0 * dw0_dy + dz_d1 * dw1_dy;
    double rowZ = static_cast<double>(v2.z) + dz_d0 * rowW0 + dz_d1 * rowW1 + 0.5;

    const float dr_d0 = static_cast<float>(v0.r) - static_cast<float>(v2.r);
    const float dr_d1 = static_cast<float>(v1.r) - static_cast<float>(v2.r);
    const float dg_d0 = static_cast<float>(v0.g) - static_cast<float>(v2.g);
    const float dg_d1 = static_cast<float>(v1.g) - static_cast<float>(v2.g);
    const float db_d0 = static_cast<float>(v0.b) - static_cast<float>(v2.b);
    const float db_d1 = static_cast<float>(v1.b) - static_cast<float>(v2.b);
    const float da_d0 = static_cast<float>(v0.a) - static_cast<float>(v2.a);
    const float da_d1 = static_cast<float>(v1.a) - static_cast<float>(v2.a);

    const float ds_d0 = v0.s - v2.s, ds_d1 = v1.s - v2.s;
    const float dt_d0 = v0.t - v2.t, dt_d1 = v1.t - v2.t;
    const float dq_d0 = v0.q - v2.q, dq_d1 = v1.q - v2.q;

    const float du_d0 = static_cast<float>(v0.u) - static_cast<float>(v2.u);
    const float du_d1 = static_cast<float>(v1.u) - static_cast<float>(v2.u);
    const float dv_d0 = static_cast<float>(v0.v) - static_cast<float>(v2.v);
    const float dv_d1 = static_cast<float>(v1.v) - static_cast<float>(v2.v);

    const float dfog_d0 = static_cast<float>(v0.fog) - static_cast<float>(v2.fog);
    const float dfog_d1 = static_cast<float>(v1.fog) - static_cast<float>(v2.fog);

    const auto rasterRows = [&](int yStart, int yEnd)
    {
        const float dy = static_cast<float>(yStart - minY);
        float sRowW0 = rowW0 + dw0_dy * dy;
        float sRowW1 = rowW1 + dw1_dy * dy;
        double sRowZ = rowZ + dz_dy * static_cast<double>(dy);

        for (int y = yStart; y <= yEnd; ++y, sRowW0 += dw0_dy, sRowW1 += dw1_dy, sRowZ += dz_dy)
        {
            float w0 = sRowW0;
            float w1 = sRowW1;
            double curZ = sRowZ;
            bool entered = false;

            for (int x = minX; x <= maxX; ++x, w0 += dw0_dx, w1 += dw1_dx, curZ += dz_dx)
            {
                const float w2 = 1.0f - w0 - w1;
                if (w0 < -kEdgeEpsilon || w1 < -kEdgeEpsilon || w2 < -kEdgeEpsilon)
                {
                    if (entered)
                        break;
                    continue;
                }
                entered = true;

                const u32 zu = maskZForPsm(static_cast<u32>(curZ), zpsm);
                if (ztestMethod == 2u)
                {
                    if (zu < readZFn(m_vram, zbp, fbw, x, y))
                        continue;
                }
                else if (ztestMethod == 3u)
                {
                    if (zu <= readZFn(m_vram, zbp, fbw, x, y))
                        continue;
                }

            uint8_t r, g, b, a;
            if (state.prim.iip)
            {
                r = clampU8(static_cast<int>(static_cast<float>(v2.r) + dr_d0 * w0 + dr_d1 * w1));
                g = clampU8(static_cast<int>(static_cast<float>(v2.g) + dg_d0 * w0 + dg_d1 * w1));
                b = clampU8(static_cast<int>(static_cast<float>(v2.b) + db_d0 * w0 + db_d1 * w1));
                a = clampU8(static_cast<int>(static_cast<float>(v2.a) + da_d0 * w0 + da_d1 * w1));
            }
            else
            {
                r = v2.r;
                g = v2.g;
                b = v2.b;
                a = v2.a;
            }

            if (state.prim.tme)
            {
                uint32_t texel = 0xFFFF00FFu;
                if (texPixels)
                {
                    if (state.prim.fst)
                    {
                        const float uf = (static_cast<float>(v2.u) + du_d0 * w0 + du_d1 * w1) * (1.0f / 16.0f);
                        const float vf = (static_cast<float>(v2.v) + dv_d0 * w0 + dv_d1 * w1) * (1.0f / 16.0f);
                        texel = sampleDecodedTexel(texPixels, texW, texH, wrapU, wrapV, minU, maxU, minV, maxV, uf, vf, linear);
                    }
                    else
                    {
                        const float is = v2.s + ds_d0 * w0 + ds_d1 * w1;
                        const float it = v2.t + dt_d0 * w0 + dt_d1 * w1;
                        const float iq = v2.q + dq_d0 * w0 + dq_d1 * w1;
                        const float invQ = 1.0f / fabsQ(iq);
                        const float uf = is * invQ * static_cast<float>(texW);
                        const float vf = it * invQ * static_cast<float>(texH);
                        texel = sampleDecodedTexel(texPixels, texW, texH, wrapU, wrapV, minU, maxU, minV, maxV, uf, vf, linear);
                    }
                }
                else
                {
                    float is, it, iq;
                    uint16_t iu, iv;
                    if (state.prim.fst)
                    {
                        iu = static_cast<uint16_t>(static_cast<float>(v2.u) + du_d0 * w0 + du_d1 * w1);
                        iv = static_cast<uint16_t>(static_cast<float>(v2.v) + dv_d0 * w0 + dv_d1 * w1);
                        is = 0.0f;
                        it = 0.0f;
                        iq = 1.0f;
                    }
                    else
                    {
                        is = v2.s + ds_d0 * w0 + ds_d1 * w1;
                        it = v2.t + dt_d0 * w0 + dt_d1 * w1;
                        iq = v2.q + dq_d0 * w0 + dq_d1 * w1;
                        iu = 0;
                        iv = 0;
                    }
                    texel = SampleTexture(state, is, it, iq, iu, iv);
                }

                const uint8_t tr = static_cast<uint8_t>(texel & 0xFF);
                const uint8_t tg = static_cast<uint8_t>((texel >> 8) & 0xFF);
                const uint8_t tb = static_cast<uint8_t>((texel >> 16) & 0xFF);
                const uint8_t ta = static_cast<uint8_t>((texel >> 24) & 0xFF);

                const TextureCombineResult color = combineTexture(tex, r, g, b, a, tr, tg, tb, ta);
                r = color.r;
                g = color.g;
                b = color.b;
                a = color.a;
            }

            if (state.prim.fge)
            {
                const uint8_t fog = clampU8(static_cast<int>(static_cast<float>(v2.fog) + dfog_d0 * w0 + dfog_d1 * w1));
                const uint32_t inverseFog = 255u - fog;
                r = static_cast<uint8_t>(((static_cast<uint32_t>(fog) * r) >> 8) + ((inverseFog * state.fogR) >> 8));
                g = static_cast<uint8_t>(((static_cast<uint32_t>(fog) * g) >> 8) + ((inverseFog * state.fogG) >> 8));
                b = static_cast<uint8_t>(((static_cast<uint32_t>(fog) * b) >> 8) + ((inverseFog * state.fogB) >> 8));
            }

            const PixelWriteMask writeMask = classifyAlphaTest(ctx.test, a, static_cast<uint8_t>(fpsm));
            if (!writeMask.writesAnything())
                continue;

            const bool preserveDestinationAlpha = writeMask.writeRgb && !writeMask.writeAlpha && fpsm == GS_PSM_CT32;
            const bool frmw = destinationAlphaTestEnabled ||
                              (writeMask.writesFramebuffer() && ((ctx.frame.fbmsk != 0) || alphaBlendEnabled || preserveDestinationAlpha));

            u32 rawFramebufferPixel = 0;
            u32 fbrgba = 0;
            if (frmw)
            {
                rawFramebufferPixel = readColorFn(m_vram, fbp, fbw, x, y);
                fbrgba = rawFramebufferPixel;
                if (is16BitColor)
                    fbrgba = Rgba5551ToRgba8888(fbrgba);
                else if (fpsm == GS_PSM_CT24)
                    fbrgba |= 0x80000000u;
            }

            if (destinationAlphaTestEnabled && !passesDestinationAlphaTest(ctx.test, static_cast<uint8_t>(fpsm), rawFramebufferPixel))
                continue;

            if (writeMask.writesFramebuffer())
            {
                if (alphaBlendEnabled && !(state.pabe && (a & 0x80u) == 0u))
                {
                    const uint8_t dr = fbrgba & 0xFF;
                    const uint8_t dg = (fbrgba >> 8) & 0xFF;
                    const uint8_t db = (fbrgba >> 16) & 0xFF;
                    const uint8_t da = (fbrgba >> 24) & 0xFF;

                    auto pickRGB = [&](uint8_t sel, int cs, int cd) -> int
                    {
                        if (sel == 0)
                            return cs;
                        if (sel == 1)
                            return cd;
                        return 0;
                    };
                    const int cAlpha = (csel == 0) ? a : (csel == 1) ? da : alphaFix;

                    r = clampU8(((pickRGB(asel, r, dr) - pickRGB(bsel, r, dr)) * cAlpha >> 7) + pickRGB(dsel, r, dr));
                    g = clampU8(((pickRGB(asel, g, dg) - pickRGB(bsel, g, dg)) * cAlpha >> 7) + pickRGB(dsel, g, dg));
                    b = clampU8(((pickRGB(asel, b, db) - pickRGB(bsel, b, db)) * cAlpha >> 7) + pickRGB(dsel, b, db));
                }

                if (writeMask.writeAlpha && fbaEnabled)
                    a = static_cast<uint8_t>(a | 0x80u);

                u32 pixel = pack32(r, g, b, a);
                if (ctx.frame.fbmsk != 0)
                    pixel = (pixel & ~ctx.frame.fbmsk) | (fbrgba & ctx.frame.fbmsk);
                if (preserveDestinationAlpha)
                    pixel = (pixel & 0x00FFFFFFu) | (fbrgba & 0xFF000000u);
                if (is16BitColor)
                    pixel = Rgba8888ToRgba5551(pixel);

                writeColorFn(m_vram, fbp, fbw, x, y, pixel);
            }

            if (writeMask.writeDepth && writeDepthEnabled)
            {
                writeZFn(m_vram, zbp, fbw, x, y, zu);
            }
        }
    }
    };

    const uint64_t bboxArea = static_cast<uint64_t>(maxX - minX + 1) * static_cast<uint64_t>(maxY - minY + 1);
    if ((texPixels != nullptr || !state.prim.tme) &&
        bitsPerPixel(fpsm) >= 16u && bitsPerPixel(zpsm) >= 16u &&
        (maxY - minY + 1) >= 16 && bboxArea >= 8192u)
    {
        getScanlinePool().run(minY, maxY, rasterRows);
    }
    else
    {
        rasterRows(minY, maxY);
    }
}

void GSCpuBackend::DrawLine(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const auto &ctx = state.context;

    int ofx = ctx.xyoffset.ofx >> 4;
    int ofy = ctx.xyoffset.ofy >> 4;

    int x0 = static_cast<int>(v0.x) - ofx;
    int y0 = static_cast<int>(v0.y) - ofy;
    int x1 = static_cast<int>(v1.x) - ofx;
    int y1 = static_cast<int>(v1.y) - ofy;

    int dx = std::abs(x1 - x0);
    int dy = -std::abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    int totalSteps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
    if (totalSteps == 0)
        totalSteps = 1;
    int step = 0;

    for (;;)
    {
        float t = static_cast<float>(step) / static_cast<float>(totalSteps);
        uint8_t r, g, b, a;
        if (state.prim.iip)
        {
            r = clampU8(static_cast<int>(v0.r + (v1.r - v0.r) * t));
            g = clampU8(static_cast<int>(v0.g + (v1.g - v0.g) * t));
            b = clampU8(static_cast<int>(v0.b + (v1.b - v0.b) * t));
            a = clampU8(static_cast<int>(v0.a + (v1.a - v0.a) * t));
        }
        else
        {
            r = v1.r;
            g = v1.g;
            b = v1.b;
            a = v1.a;
        }

        double z = (v0.z + (v1.z - v0.z) * t);
        const uint8_t fog = clampU8(static_cast<int>(v0.fog + (v1.fog - v0.fog) * t));
        WritePixel(state, x0, y0, static_cast<u32>(z), r, g, b, a, fog);

        if (x0 == x1 && y0 == y1)
            break;

        int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            y0 += sy;
        }
        ++step;
    }
}

// Cached: called for every texture upload and getenv scans the env block.
static bool traceUploadEnabled()
{
    static const bool enabled = std::getenv("PS2X_TRACE_UPLOAD") != nullptr;
    return enabled;
}

void GSCpuBackend::BeginTransfer(const GSTransferCommand &command)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (traceUploadEnabled())
    {
        static uint32_t beginCount = 0u;
        if (beginCount++ < 12u)
            std::fprintf(stderr,
                         "[upload] begin dir=%u dbp=0x%x dbw=%u dpsm=0x%x sbp=0x%x"
                         " rrw=%u rrh=%u dsax=%u dsay=%u\n",
                         command.direction, command.bitbltbuf.dbp, command.bitbltbuf.dbw,
                         command.bitbltbuf.dpsm, command.bitbltbuf.sbp,
                         command.trxreg.rrw, command.trxreg.rrh,
                         command.trxpos.dsax, command.trxpos.dsay);
    }
    m_transfer = command;
    m_transferState.x = command.trxpos.dsax;
    m_transferState.y = command.trxpos.dsay;
    m_transferState.totalPixels = static_cast<uint32_t>(command.trxreg.rrw) * static_cast<uint32_t>(command.trxreg.rrh);
    m_transferState.copiedPixels = 0u;
    m_transferState.direction = command.direction;
    m_transferState.localToHostPendingBytes = 0u;

    if (command.direction == 2u)
        PerformLocalToLocalTransfer();
    else if (command.direction == 1u)
        PerformLocalToHostTransfer();
}

void GSCpuBackend::UploadImage(const uint8_t *data, uint32_t sizeBytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!data || sizeBytes == 0u || !m_vram || m_transferState.direction != 0u)
        return;
    if (m_transfer.trxreg.rrw == 0u || m_transfer.trxreg.rrh == 0u || m_transferState.totalPixels == 0u)
        return;

    if (traceUploadEnabled())
    {
        static uint32_t uploadCount = 0u;
        if (uploadCount++ < 16u)
            std::fprintf(stderr,
                         "[upload] data size=%u dbp=0x%x dbw=%u dpsm=0x%x"
                         " copied=%u/%u x=%u y=%u\n",
                         sizeBytes, m_transfer.bitbltbuf.dbp,
                         std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u),
                         m_transfer.bitbltbuf.dpsm, m_transferState.copiedPixels,
                         m_transferState.totalPixels, m_transferState.x,
                         m_transferState.y);
    }
    const uint32_t dbp = m_transfer.bitbltbuf.dbp;
    const uint32_t dbw = std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u);
    const uint8_t dpsm = m_transfer.bitbltbuf.dpsm;
    const uint32_t rrw = m_transfer.trxreg.rrw;
    const uint32_t dsax = m_transfer.trxpos.dsax;
    uint32_t offset = 0u;
    s_texCacheVramGen.fetch_add(1u, std::memory_order_release);

    auto advancePixel = [&](uint32_t count)
    {
        const uint32_t totalPixels = m_transferState.totalPixels;
        m_transferState.copiedPixels =
            std::min<uint32_t>(totalPixels, m_transferState.copiedPixels + count);

        if (m_transferState.copiedPixels >= totalPixels)
        {
            m_transferState.direction = 3u;
            m_transferState.totalPixels = 0u;
            return;
        }

        m_transferState.x = dsax + (m_transferState.copiedPixels % rrw);
        m_transferState.y = m_transfer.trxpos.dsay + (m_transferState.copiedPixels / rrw);
    };

    while (offset < sizeBytes && m_transferState.direction == 0u)
    {
        switch (dpsm)
        {
        case GS_PSM_CT32:
        case GS_PSM_Z32:
        {
            if (sizeBytes - offset < 4u)
                return;
            uint32_t value = 0u;
            std::memcpy(&value, data + offset, sizeof(value));
            WriteVramUnlocked(dpsm, dbp, dbw, m_transferState.x, m_transferState.y, value);
            offset += 4u;
            advancePixel(1u);
            break;
        }
        case GS_PSM_CT24:
        case GS_PSM_Z24:
        {
            if (sizeBytes - offset < 3u)
                return;
            const uint32_t value = static_cast<uint32_t>(data[offset]) |
                                   (static_cast<uint32_t>(data[offset + 1u]) << 8u) |
                                   (static_cast<uint32_t>(data[offset + 2u]) << 16u);
            WriteVramUnlocked(dpsm, dbp, dbw, m_transferState.x, m_transferState.y, value);
            offset += 3u;
            advancePixel(1u);
            break;
        }
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
        {
            if (sizeBytes - offset < 2u)
                return;
            uint16_t value = 0u;
            std::memcpy(&value, data + offset, sizeof(value));
            WriteVramUnlocked(dpsm, dbp, dbw, m_transferState.x, m_transferState.y, value);
            offset += 2u;
            advancePixel(1u);
            break;
        }
        case GS_PSM_T8:
        case GS_PSM_T8H:
        {
            // One row at a time: no per-pixel division and no state update.
            const uint32_t run = std::min<uint32_t>(
                sizeBytes - offset, rrw - (m_transferState.x - dsax));
            const WriteVramFunc write = m_writeVramFuncs[dpsm & 0x3Fu];
            for (uint32_t i = 0u; i < run; ++i)
                write(m_vram, dbp, dbw, m_transferState.x + i, m_transferState.y, data[offset + i]);
            offset += run;
            advancePixel(run);
            break;
        }
        case GS_PSM_T4:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
        {
            const uint32_t rowLeft = rrw - (m_transferState.x - dsax);
            const uint32_t pairs = std::min({sizeBytes - offset, rowLeft / 2u,
                                             (m_transferState.totalPixels - m_transferState.copiedPixels) / 2u});
            if (pairs > 0u)
            {
                const WriteVramFunc write = m_writeVramFuncs[dpsm & 0x3Fu];
                for (uint32_t i = 0u; i < pairs; ++i)
                {
                    const uint8_t pair = data[offset + i];
                    const uint32_t x = m_transferState.x + 2u * i;
                    write(m_vram, dbp, dbw, x, m_transferState.y, pair & 0x0Fu);
                    write(m_vram, dbp, dbw, x + 1u, m_transferState.y, (pair >> 4u) & 0x0Fu);
                }
                offset += pairs;
                advancePixel(2u * pairs);
                break;
            }
            const uint8_t packed = data[offset++];
            const uint32_t firstPixel = m_transferState.copiedPixels;
            WriteVramUnlocked(dpsm, dbp, dbw,
                              dsax + (firstPixel % rrw),
                              m_transfer.trxpos.dsay + (firstPixel / rrw),
                              packed & 0x0Fu);
            if (firstPixel + 1u < m_transferState.totalPixels)
            {
                const uint32_t secondPixel = firstPixel + 1u;
                WriteVramUnlocked(dpsm, dbp, dbw,
                                  dsax + (secondPixel % rrw),
                                  m_transfer.trxpos.dsay + (secondPixel / rrw),
                                  (packed >> 4u) & 0x0Fu);
            }
            advancePixel(std::min<uint32_t>(2u, m_transferState.totalPixels - firstPixel));
            break;
        }
        default:
            return;
        }
    }
}

void GSCpuBackend::PerformLocalToLocalTransfer()
{
    if (!m_vram)
        return;

    const uint32_t rrw = m_transfer.trxreg.rrw;
    const uint32_t rrh = m_transfer.trxreg.rrh;
    const uint32_t total = rrw * rrh;
    if (total == 0u)
    {
        m_transferState.direction = 3u;
        return;
    }

    for (uint32_t pixel = 0; pixel < total; ++pixel)
    {
        uint32_t x = pixel % rrw;
        uint32_t y = pixel / rrw;
        if ((m_transfer.trxpos.dir & 0x2u) != 0u)
            x = rrw - x - 1u;
        if ((m_transfer.trxpos.dir & 0x1u) != 0u)
            y = rrh - y - 1u;

        const uint32_t value = ReadVramUnlocked(m_transfer.bitbltbuf.spsm,
                                                m_transfer.bitbltbuf.sbp,
                                                std::max<uint32_t>(m_transfer.bitbltbuf.sbw, 1u),
                                                x + m_transfer.trxpos.ssax,
                                                y + m_transfer.trxpos.ssay);
        WriteVramUnlocked(m_transfer.bitbltbuf.dpsm,
                          m_transfer.bitbltbuf.dbp,
                          std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u),
                          x + m_transfer.trxpos.dsax,
                          y + m_transfer.trxpos.dsay,
                          value);
    }

    m_transferState.copiedPixels = total;
    m_transferState.direction = 3u;
    s_texCacheVramGen.fetch_add(1u, std::memory_order_release);
}

void GSCpuBackend::PerformLocalToHostTransfer()
{
    m_localToHostBuffer.clear();
    m_localToHostReadPos = 0u;
    if (!m_vram)
        return;

    const uint32_t rrw = m_transfer.trxreg.rrw;
    const uint32_t rrh = m_transfer.trxreg.rrh;
    const uint32_t sbw = std::max<uint32_t>(m_transfer.bitbltbuf.sbw, 1u);
    const uint8_t spsm = m_transfer.bitbltbuf.spsm;
    const uint32_t bpp = static_cast<uint32_t>(GSMem::BitsPerPixel(static_cast<GSMem::PixelStorageMode>(spsm)));
    const uint32_t total = rrw * rrh;
    m_localToHostBuffer.reserve((static_cast<size_t>(total) * bpp + 7u) / 8u);

    for (uint32_t pixel = 0u; pixel < total; ++pixel)
    {
        const uint32_t x = pixel % rrw;
        const uint32_t y = pixel / rrw;
        const uint32_t value = ReadVramUnlocked(spsm,
                                                m_transfer.bitbltbuf.sbp,
                                                sbw,
                                                x + m_transfer.trxpos.ssax,
                                                y + m_transfer.trxpos.ssay);
        switch (bpp)
        {
        case 32:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 16u));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 24u));
            break;
        case 24:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 16u));
            break;
        case 16:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
            break;
        case 8:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            break;
        case 4:
        {
            if ((pixel & 1u) != 0u)
                break;
            uint32_t next = 0u;
            if (pixel + 1u < total)
            {
                const uint32_t nextPixel = pixel + 1u;
                const uint32_t nextX = nextPixel % rrw;
                const uint32_t nextY = nextPixel / rrw;
                next = ReadVramUnlocked(spsm, m_transfer.bitbltbuf.sbp, sbw,
                                        nextX + m_transfer.trxpos.ssax,
                                        nextY + m_transfer.trxpos.ssay);
            }
            m_localToHostBuffer.push_back(static_cast<uint8_t>((value & 0x0Fu) | ((next & 0x0Fu) << 4u)));
            break;
        }
        default:
            break;
        }
    }

    m_transferState.copiedPixels = total;
    m_transferState.localToHostPendingBytes = m_localToHostBuffer.size();
}

uint32_t GSCpuBackend::ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!dst || maxBytes == 0u || m_localToHostReadPos >= m_localToHostBuffer.size())
        return 0u;
    const size_t count = std::min<size_t>(maxBytes, m_localToHostBuffer.size() - m_localToHostReadPos);
    std::memcpy(dst, m_localToHostBuffer.data() + m_localToHostReadPos, count);
    m_localToHostReadPos += count;
    m_transferState.localToHostPendingBytes = m_localToHostBuffer.size() - m_localToHostReadPos;
    return static_cast<uint32_t>(count);
}

bool GSCpuBackend::ClearFramebuffer(const GSContext &context, uint32_t rgba)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram || context.frame.fbw == 0u)
        return false;

    const uint32_t x0 = context.scissor.x0;
    const uint32_t x1 = std::max<uint32_t>(x0, context.scissor.x1);
    const uint32_t y0 = context.scissor.y0;
    const uint32_t y1 = std::max<uint32_t>(y0, context.scissor.y1);
    uint8_t r = static_cast<uint8_t>(rgba);
    uint8_t g = static_cast<uint8_t>(rgba >> 8u);
    uint8_t b = static_cast<uint8_t>(rgba >> 16u);
    uint8_t a = static_cast<uint8_t>(rgba >> 24u);
    if ((context.fba & 1ull) != 0ull && context.frame.psm != GS_PSM_CT24)
        a |= 0x80u;

    const uint32_t fbp = GSInternal::framePageBaseToBlock(context.frame.fbp);
    const uint32_t fbw = std::max<uint32_t>(context.frame.fbw, 1u);
    if (context.frame.psm == GS_PSM_CT32 || context.frame.psm == GS_PSM_CT24)
    {
        const uint32_t source = static_cast<uint32_t>(r) |
                                (static_cast<uint32_t>(g) << 8u) |
                                (static_cast<uint32_t>(b) << 16u) |
                                (static_cast<uint32_t>(a) << 24u);
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x)
            {
                uint32_t pixel = source;
                if (context.frame.fbmsk != 0u)
                {
                    const uint32_t old = ReadVramUnlocked(context.frame.psm, fbp, fbw, x, y);
                    pixel = (pixel & ~context.frame.fbmsk) | (old & context.frame.fbmsk);
                }
                WriteVramUnlocked(context.frame.psm, fbp, fbw, x, y, pixel);
            }
        return true;
    }

    if (context.frame.psm == GS_PSM_CT16 || context.frame.psm == GS_PSM_CT16S)
    {
        const uint16_t source = encodeFramePixelPSMCT16(r, g, b, a);
        const uint16_t mask = static_cast<uint16_t>(context.frame.fbmsk);
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x)
            {
                uint16_t pixel = source;
                if (mask != 0u)
                {
                    const uint16_t old = static_cast<uint16_t>(ReadVramUnlocked(context.frame.psm, fbp, fbw, x, y));
                    pixel = static_cast<uint16_t>((pixel & ~mask) | (old & mask));
                }
                WriteVramUnlocked(context.frame.psm, fbp, fbw, x, y, pixel);
            }
        return true;
    }
    return false;
}

bool GSCpuBackend::CopyFrameToHostRgba(const GSFrameReg &frame,
                                       uint32_t width,
                                       uint32_t height,
                                       std::vector<uint8_t> &outPixels,
                                       bool preserveAlpha,
                                       bool useLocalMemoryLayout,
                                       bool frameBaseIsPages,
                                       uint32_t sourceOriginX,
                                       uint32_t sourceOriginY) const
{
    if (!m_vram || m_vramSize == 0u)
        return false;

    outPixels.assign(kHostFrameWidth * kHostFrameHeight * 4u, 0u);
    // VRAM wrap: wrap frame bases linearly within local memory size.
    const uint32_t baseBytes =
        (frameBaseIsPages ? frame.fbp * 8192u : frame.fbp * 256u) % m_vramSize;
    const uint32_t basePtr =
        (frameBaseIsPages ? GSInternal::framePageBaseToBlock(frame.fbp)
                          : frame.fbp) %
        static_cast<uint32_t>(m_vramSize / 256u);
    const uint32_t fbw = frame.fbw ? frame.fbw : kHostFrameWidth / 64u;
    const uint32_t bytesPerPixel = (frame.psm == GS_PSM_CT16 || frame.psm == GS_PSM_CT16S) ? 2u : 4u;
    const uint32_t stride = fbw * 64u * bytesPerPixel;

    for (uint32_t y = 0; y < height; ++y)
    {
        uint8_t *dst = outPixels.data() + y * kHostFrameWidth * 4u;
        for (uint32_t x = 0; x < width; ++x)
        {
            const uint32_t sx = sourceOriginX + x;
            const uint32_t sy = sourceOriginY + y;
            if (frame.psm == GS_PSM_CT32 || frame.psm == GS_PSM_CT24)
            {
                uint32_t color = 0u;
                if (useLocalMemoryLayout)
                    color = ReadVramUnlocked(frame.psm, basePtr, fbw, sx, sy);
                else
                {
                    const uint32_t pixelBytes = frame.psm == GS_PSM_CT24 ? 3u : 4u;
                    const uint64_t offset = static_cast<uint64_t>(baseBytes) + static_cast<uint64_t>(sy) * stride + static_cast<uint64_t>(sx) * pixelBytes;
                    if (offset + pixelBytes > m_vramSize)
                        return false;
                    color = m_vram[offset] | (static_cast<uint32_t>(m_vram[offset + 1u]) << 8u) |
                            (static_cast<uint32_t>(m_vram[offset + 2u]) << 16u);
                    if (pixelBytes == 4u)
                        color |= static_cast<uint32_t>(m_vram[offset + 3u]) << 24u;
                }
                dst[x * 4u] = static_cast<uint8_t>(color);
                dst[x * 4u + 1u] = static_cast<uint8_t>(color >> 8u);
                dst[x * 4u + 2u] = static_cast<uint8_t>(color >> 16u);
                dst[x * 4u + 3u] = preserveAlpha && frame.psm != GS_PSM_CT24 ? static_cast<uint8_t>(color >> 24u) : 255u;
            }
            else if (frame.psm == GS_PSM_CT16 || frame.psm == GS_PSM_CT16S)
            {
                uint16_t color = 0u;
                if (useLocalMemoryLayout)
                    color = static_cast<uint16_t>(ReadVramUnlocked(frame.psm, basePtr, fbw, sx, sy));
                else
                {
                    const uint64_t offset = static_cast<uint64_t>(baseBytes) + static_cast<uint64_t>(sy) * stride + static_cast<uint64_t>(sx) * 2u;
                    if (offset + 2u > m_vramSize)
                        return false;
                    std::memcpy(&color, m_vram + offset, sizeof(color));
                }
                const uint32_t r = color & 31u;
                const uint32_t g = (color >> 5u) & 31u;
                const uint32_t b = (color >> 10u) & 31u;
                dst[x * 4u] = static_cast<uint8_t>((r << 3u) | (r >> 2u));
                dst[x * 4u + 1u] = static_cast<uint8_t>((g << 3u) | (g >> 2u));
                dst[x * 4u + 2u] = static_cast<uint8_t>((b << 3u) | (b >> 2u));
                dst[x * 4u + 3u] = preserveAlpha ? ((color & 0x8000u) ? 0x80u : 0u) : 255u;
            }
            else
            {
                outPixels.clear();
                return false;
            }
        }
    }
    {
        // PS2X_TRACE_PRESENT: a sampled checksum tells us when the guest
        // stops drawing (all-zero frame) without dumping 4 MiB of VRAM.
        static const bool tracePresent = std::getenv("PS2X_TRACE_PRESENT") != nullptr;
        static uint32_t presentCount = 0u;
        if (tracePresent && (presentCount++ % 240u) == 0u)
        {
            uint32_t nonzero = 0u;
            for (size_t i = 0u; i < outPixels.size(); i += 64u)
                nonzero += outPixels[i] != 0u ? 1u : 0u;
            std::fprintf(stderr, "[framecheck] n=%u nonzero=%u/%zu fbp=%u psm=%u\n",
                         presentCount, nonzero, outPixels.size() / 64u,
                         frame.fbp, static_cast<uint32_t>(frame.psm));
        }
    }
    return true;
}

PresentationFrame GSCpuBackend::Present(const GSPresentationRequest &request)
{
    // Snapshot local memory under the backend lock, then perform the expensive
    // display conversion without holding the producer-side raster lock.
    thread_local std::vector<uint8_t> snapshot;
    SnapshotVram(snapshot);
    if (snapshot.empty())
        return {};

    thread_local GSCpuBackend snapshotBackend;
    snapshotBackend.Initialize(snapshot.data(), static_cast<uint32_t>(snapshot.size()));
    return snapshotBackend.PresentFromLocalMemory(request);
}

PresentationFrame GSCpuBackend::PresentFromLocalMemory(const GSPresentationRequest &request)
{
    PresentationFrame result{};
    const GSPmodeState pmode = decodePmode(request.pmode);
    const GSSmode2State smode2 = decodeSMode2(request.smode2);
    const bool fieldMode = smode2.interlaced && !smode2.frameMode;
    const bool oddField = (request.vsyncTick & 1ull) != 0ull;
    const GSFrameReg displayFrame1 = decodeDisplayFrame(request.dispfb1);
    const GSFrameReg displayFrame2 = decodeDisplayFrame(request.dispfb2);
    const GSDisplayReadOrigin origin1 = decodeDisplayReadOrigin(request.dispfb1);
    const GSDisplayReadOrigin origin2 = decodeDisplayReadOrigin(request.dispfb2);
    uint32_t width1 = 0u, height1 = 0u, width2 = 0u, height2 = 0u;
    decodeDisplaySize(request.display1, width1, height1);
    decodeDisplaySize(request.display2, width2, height2);
    const bool valid1 = pmode.enableCrt1 && hasDisplaySetup(request.display1, displayFrame1);
    const bool valid2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, displayFrame2);
    if (!valid1 && !valid2)
        return result;

    auto copySource = [&](const GSFrameReg &displayFrame,
                          const GSDisplayReadOrigin &origin,
                          uint32_t width,
                          uint32_t height,
                          bool allowPreferred,
                          bool preserveAlpha,
                          GSFrameReg &selected,
                          std::vector<uint8_t> &pixels,
                          bool &usedPreferred) -> bool
    {
        selected = displayFrame;
        pixels.clear();
        usedPreferred = false;
        if (allowPreferred && request.hasPreferredSource && request.preferredDestFbp == displayFrame.fbp &&
            (request.preferredSource.fbw != 0u || request.preferredSource.fbp != displayFrame.fbp) &&
            CopyFrameToHostRgba(request.preferredSource, width, height, pixels, preserveAlpha, true, false, 0u, 0u))
        {
            // The IMAGE source can target FBP 0 for an offscreen pass (PSMCT32)
            // while DISPFB1 still presents the PSMCT16S scene. Presenting that
            // empty pass paints the screen black, so only keep it when it has
            // actual pixels; otherwise fall through to the display frame.
            if (countNonBlackPixels(pixels, width, height) != 0u)
            {
                selected = request.preferredSource;
                usedPreferred = true;
            }
            else
            {
                pixels.clear();
            }
        }
        if (pixels.empty() && !CopyFrameToHostRgba(displayFrame, width, height, pixels, preserveAlpha, true, true, origin.x, origin.y))
            return false;

        if (!usedPreferred && displayFrame.fbp == 0u && countNonBlackPixels(pixels, width, height) == 0u)
        {
            for (const GSFrameReg &candidate : request.contextFrames)
            {
                if (candidate.fbp == selected.fbp && candidate.fbw == selected.fbw && candidate.psm == selected.psm)
                    continue;
                std::vector<uint8_t> candidatePixels;
                if (!CopyFrameToHostRgba(candidate, width, height, candidatePixels, preserveAlpha, true, true, 0u, 0u))
                    continue;
                if (countNonBlackPixels(candidatePixels, width, height) == 0u)
                    continue;
                selected = candidate;
                pixels.swap(candidatePixels);
                break;
            }
        }
        return true;
    };

    if (valid1 && valid2)
    {
        GSFrameReg selected1{}, selected2{};
        std::vector<uint8_t> crt1, crt2;
        bool preferred1 = false, preferred2 = false;
        if (copySource(displayFrame1, origin1, width1, height1, false, true, selected1, crt1, preferred1) &&
            copySource(displayFrame2, origin2, width2, height2, false, true, selected2, crt2, preferred2))
        {
            result.width = std::max(width1, width2);
            result.height = std::max(height1, height2);
            result.pixels.assign(kHostFrameWidth * kHostFrameHeight * 4u, 0u);
            const uint8_t bgR = static_cast<uint8_t>(request.bgcolor);
            const uint8_t bgG = static_cast<uint8_t>(request.bgcolor >> 8u);
            const uint8_t bgB = static_cast<uint8_t>(request.bgcolor >> 16u);
            for (uint32_t y = 0; y < result.height; ++y)
                for (uint32_t x = 0; x < result.width; ++x)
                {
                    uint8_t *dst = result.pixels.data() + (y * kHostFrameWidth + x) * 4u;
                    dst[0] = bgR;
                    dst[1] = bgG;
                    dst[2] = bgB;
                    dst[3] = pmode.alp;
                }
            if (!pmode.slbg)
                for (uint32_t y = 0; y < height2; ++y)
                    std::memcpy(result.pixels.data() + y * kHostFrameWidth * 4u, crt2.data() + y * kHostFrameWidth * 4u, width2 * 4u);
            for (uint32_t y = 0; y < height1; ++y)
                for (uint32_t x = 0; x < width1; ++x)
                {
                    const uint8_t *src = crt1.data() + (y * kHostFrameWidth + x) * 4u;
                    uint8_t *dst = result.pixels.data() + (y * kHostFrameWidth + x) * 4u;
                    const uint32_t factor = pmode.mmod ? pmode.alp : std::min<uint32_t>(255u, static_cast<uint32_t>(src[3]) * 2u);
                    dst[0] = blendPresentationChannel(src[0], dst[0], factor);
                    dst[1] = blendPresentationChannel(src[1], dst[1], factor);
                    dst[2] = blendPresentationChannel(src[2], dst[2], factor);
                    dst[3] = pmode.amod ? dst[3] : src[3];
                }
            normalizePresentationAlpha(result.pixels, result.width, result.height);
            if (fieldMode)
                applyFieldPresentation(result.pixels, result.width, result.height, oddField);
            {
                static const bool tracePresent = std::getenv("PS2X_TRACE_PRESENT") != nullptr;
                static uint32_t dualCount = 0u;
                if (tracePresent && (dualCount++ % 240u) == 0u)
                    std::fprintf(stderr,
                                 "[dualsel] n=%u crt1psm=%u crt1nonblack=%u "
                                 "crt2psm=%u crt2nonblack=%u slbg=%u "
                                 "w1=%u h1=%u w2=%u h2=%u\n",
                                 dualCount,
                                 static_cast<uint32_t>(selected1.psm),
                                 countNonBlackPixels(crt1, width1, height1),
                                 static_cast<uint32_t>(selected2.psm),
                                 countNonBlackPixels(crt2, width2, height2),
                                 pmode.slbg ? 1u : 0u,
                                 width1, height1, width2, height2);
            }
            result.displayFbp = displayFrame1.fbp;
            result.sourceFbp = selected1.fbp;
            return result;
        }
    }

    const GSFrameReg &displayFrame = valid1 ? displayFrame1 : displayFrame2;
    const GSDisplayReadOrigin &origin = valid1 ? origin1 : origin2;
    result.width = valid1 ? width1 : width2;
    result.height = valid1 ? height1 : height2;
    GSFrameReg selected = displayFrame;
    if (!copySource(displayFrame, origin, result.width, result.height, true, false, selected, result.pixels, result.usedPreferred))
        return {};
    {
        static const bool tracePresent = std::getenv("PS2X_TRACE_PRESENT") != nullptr;
        static uint32_t selCount = 0u;
        if (tracePresent && (selCount++ % 240u) == 0u)
            std::fprintf(stderr,
                         "[framesel] n=%u dispfb1=0x%016llx dispfb_psm=%u "
                         "hasPreferred=%u prefDest=%u prefFbp=%u prefPsm=%u "
                         "selectedFbp=%u selectedPsm=%u usedPreferred=%u "
                         "nonblack=%u\n",
                         selCount,
                         static_cast<unsigned long long>(request.dispfb1),
                         static_cast<uint32_t>(displayFrame.psm),
                         request.hasPreferredSource ? 1u : 0u,
                         request.preferredDestFbp, request.preferredSource.fbp,
                         static_cast<uint32_t>(request.preferredSource.psm),
                         selected.fbp, static_cast<uint32_t>(selected.psm),
                         result.usedPreferred ? 1u : 0u,
                         countNonBlackPixels(result.pixels, result.width, result.height));
    }
    if (fieldMode)
        applyFieldPresentation(result.pixels, result.width, result.height, oddField);
    normalizePresentationAlpha(result.pixels, result.width, result.height);
    result.displayFbp = displayFrame.fbp;
    result.sourceFbp = selected.fbp;
    return result;
}

// Rehashes a texture only after some VRAM or CLUT write happened.
uint64_t GSCpuBackend::memoizedSourceStamp(const GSDrawState &state, uint64_t vramGen,
                                           uint64_t clutGen) const
{
    const auto &tex = state.context.tex0;
    const uint64_t shape = (static_cast<uint64_t>(tex.tbp0) << 40) ^
                           (static_cast<uint64_t>(tex.tbw) << 32) ^
                           (static_cast<uint64_t>(tex.psm) << 24) ^
                           (static_cast<uint64_t>(state.textureWidth) << 12) ^
                           static_cast<uint64_t>(state.textureHeight);
    thread_local GsSourceStampMemo memo;
    return memo.stamp(
        {shape, vramGen, clutGen, IsIndexedTexture(tex.psm)},
        [&]
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            return gsHashTextureSource(m_vram, tex.tbp0, tex.tbw, tex.psm,
                                       state.textureWidth, state.textureHeight);
        },
        [&]
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            return gsHashTextureClut(m_clut, tex.psm);
        });
}

uint64_t GSCpuBackend::ComputeTextureKey(const GSDrawState &state) const
{
    const auto &tex = state.context.tex0;
    uint64_t vramGen = s_texCacheVramGen.load(std::memory_order_acquire);
    uint64_t clutGen = s_texCacheClutGen.load(std::memory_order_acquire);
    if (gsTextureSourceHashEnabled() && m_vram)
    {
        // The key must follow the content, or the GL path decodes on every write.
        vramGen = memoizedSourceStamp(state, vramGen, clutGen);
        clutGen = 0u;
    }
    const uint32_t texaRaw = static_cast<uint32_t>(state.texa.ta0) |
                             (static_cast<uint32_t>(state.texa.ta1) << 8u) |
                             (static_cast<uint32_t>(state.texa.aem ? 1u : 0u) << 16u);
    auto mix = [](uint64_t h, uint64_t v) -> uint64_t {
        h ^= v;
        return h * 1099511628211ull;
    };
    uint64_t h = 14695981039346656037ull;
    h = mix(h, vramGen);
    h = mix(h, clutGen);
    h = mix(h, tex.tbp0);
    h = mix(h, tex.tbw);
    h = mix(h, tex.psm);
    h = mix(h, state.textureWidth);
    h = mix(h, state.textureHeight);
    h = mix(h, tex.cbp);
    h = mix(h, tex.cpsm);
    h = mix(h, tex.csm);
    h = mix(h, tex.csa);
    h = mix(h, texaRaw);
    return h;
}

bool GSCpuBackend::DecodeTextureRgba(const GSDrawState &state, std::vector<uint32_t> &outPixels)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint32_t *pixels = getOrDecodeTexture(m_vram, m_texturePageCache, m_clut, state);
    if (!pixels)
        return false;
    const size_t count = static_cast<size_t>(state.textureWidth) * static_cast<size_t>(state.textureHeight);
    outPixels.assign(pixels, pixels + count);
    return true;
}

bool GSCpuBackend::IsIndexedTexture(uint8_t psm)
{
    return isFourBitIndexedPsm(psm) || isEightBitIndexedPsm(psm);
}

bool GSCpuBackend::DecodeTextureIndices(const GSDrawState &state, std::vector<uint8_t> &outIndices,
                                        std::array<uint32_t, 256> &outPalette)
{
    const auto &tex = state.context.tex0;
    const int texW = state.textureWidth;
    const int texH = state.textureHeight;
    if (!IsIndexedTexture(tex.psm) || texW <= 0 || texH <= 0 || texW * texH > 1024 * 1024)
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram)
        return false;
    // Same staleness rule as the RGBA decode when textures follow content.
    if (gsTextureSourceHashEnabled())
        m_texturePageCache.Invalidate();
    outIndices.resize(static_cast<size_t>(texW) * static_cast<size_t>(texH));
    uint8_t *dst = outIndices.data();
    for (int y = 0; y < texH; ++y)
        for (int x = 0; x < texW; ++x)
            *dst++ = static_cast<uint8_t>(GSMem::ReadTexture(m_texturePageCache, m_vram, tex.psm, tex.tbp0, tex.tbw, x, y));
    for (uint32_t index = 0u; index < 256u; ++index)
        outPalette[index] = lookupClutFast(m_clut, state.texa, static_cast<uint8_t>(index), tex.cpsm,
                                           tex.csm, tex.csa, tex.psm);
    return true;
}
