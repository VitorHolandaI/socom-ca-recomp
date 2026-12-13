#include "MiniTest.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_texture_source.h"
#include "runtime/gs/gs_source_stamp_memo.h"
#include "runtime/gs/ps2_gs_memory.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace
{
    // Fills the CLUT block with noise, loads it and returns how many texels
    // differ between "palette[index]" and the RGBA decode the GL path uses.
    size_t countPaletteMismatches(uint8_t psm, uint8_t cpsm, uint8_t csa)
    {
        constexpr uint32_t kTbp0 = 64u;
        constexpr uint32_t kCbp = 2000u;
        constexpr uint16_t kWidth = 64u;
        constexpr uint16_t kHeight = 32u;
        std::vector<uint8_t> vram(GSMem::MEMORY_SIZE, 0u);
        GSCpuBackend backend;
        backend.Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
        const bool fourBit = psm == 0x14u;
        for (uint32_t y = 0u; y < kHeight; ++y)
            for (uint32_t x = 0u; x < kWidth; ++x)
            {
                const uint32_t value = (x * 7u + y * 13u + (x ^ y)) & (fourBit ? 0xFu : 0xFFu);
                (fourBit ? GSMem::WriteP4 : GSMem::WriteP8)(vram.data(), kTbp0, 1u, x, y, value);
            }
        for (size_t i = 0u; i < 4096u; ++i)
            vram[static_cast<size_t>(kCbp) * 256u + i] = static_cast<uint8_t>(i * 37u + (i >> 5u) * 11u + 5u);
        GSDrawState state{};
        auto &tex = state.context.tex0;
        tex.tbp0 = kTbp0;
        tex.tbw = 1u;
        tex.psm = psm;
        tex.cbp = kCbp;
        tex.cpsm = cpsm;
        tex.csa = csa;
        tex.cld = 1u;
        state.texa.ta0 = 0x20u;
        state.texa.ta1 = 0x90u;
        state.texa.aem = true;
        state.textureWidth = kWidth;
        state.textureHeight = kHeight;
        backend.LoadClut(tex, state.texclut);

        std::vector<uint32_t> rgba;
        std::vector<uint8_t> indices;
        std::array<uint32_t, 256> palette{};
        if (!backend.DecodeTextureRgba(state, rgba) || !backend.DecodeTextureIndices(state, indices, palette))
            return rgba.size() + 1u;
        if (indices.size() != rgba.size())
            return rgba.size() + 1u;
        size_t mismatches = 0u;
        for (size_t i = 0u; i < rgba.size(); ++i)
            if (palette[indices[i]] != rgba[i])
                ++mismatches;
        return mismatches;
    }

    struct TextureLayoutCase
    {
        uint8_t psm;
        void (*write)(u8 *, u32, u32, u32, u32, u32);
    };

    // Counts sampled texels whose write leaves the source hash unchanged.
    size_t countUnseenWrites(const TextureLayoutCase &layout, uint32_t tbp0,
                             uint32_t width, uint32_t height)
    {
        constexpr uint32_t kBufferWidth = 4u;
        std::vector<uint8_t> vram(GSMem::MEMORY_SIZE, 0u);
        const auto hash = [&]()
        {
            return gsHashTextureSource(vram.data(), tbp0, kBufferWidth, layout.psm, width, height);
        };
        size_t unseen = 0u;
        for (uint32_t y = 0u; y < height; y += 7u)
            for (uint32_t x = 0u; x < width; x += 5u)
            {
                const uint64_t before = hash();
                layout.write(vram.data(), tbp0, kBufferWidth, x, y, 0xFFFFFFFFu);
                if (hash() == before)
                    ++unseen;
                layout.write(vram.data(), tbp0, kBufferWidth, x, y, 0u);
            }
        return unseen;
    }

    // Uploads `chunk` bytes at a time and compares with one write per texel.
    size_t countUploadMismatches(uint8_t psm, void (*write)(u8 *, u32, u32, u32, u32, u32),
                                 uint32_t rrw, uint32_t rrh, size_t chunk)
    {
        const bool fourBit = psm == 0x14u;
        const uint32_t texels = rrw * rrh;
        std::vector<uint8_t> payload((fourBit ? (texels + 1u) / 2u : texels));
        for (size_t i = 0u; i < payload.size(); ++i)
            payload[i] = static_cast<uint8_t>(i * 131u + (i >> 3u));
        // The swizzle tables are built by the first backend, so create it first.
        std::vector<uint8_t> vram(GSMem::MEMORY_SIZE, 0u);
        GSCpuBackend backend;
        backend.Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
        std::vector<uint8_t> expected(GSMem::MEMORY_SIZE, 0u);
        for (uint32_t pixel = 0u; pixel < texels; ++pixel)
        {
            const uint8_t byte = payload[fourBit ? pixel / 2u : pixel];
            const uint32_t value = fourBit ? ((pixel & 1u) != 0u ? byte >> 4u : byte & 0xFu) : byte;
            write(expected.data(), 64u, 4u, 3u + pixel % rrw, 2u + pixel / rrw, value);
        }
        GSTransferCommand command;
        command.bitbltbuf.dbp = 64u;
        command.bitbltbuf.dbw = 4u;
        command.bitbltbuf.dpsm = psm;
        command.trxpos.dsax = 3u;
        command.trxpos.dsay = 2u;
        command.trxreg.rrw = static_cast<uint16_t>(rrw);
        command.trxreg.rrh = static_cast<uint16_t>(rrh);
        command.direction = 0u;
        backend.BeginTransfer(command);
        for (size_t offset = 0u; offset < payload.size(); offset += chunk)
            backend.UploadImage(payload.data() + offset,
                                static_cast<uint32_t>(std::min(chunk, payload.size() - offset)));
        size_t mismatches = 0u;
        for (size_t byte = 0u; byte < vram.size(); ++byte)
            mismatches += vram[byte] != expected[byte] ? 1u : 0u;
        return mismatches;
    }
}

void register_ps2_gs_texture_source_tests()
{
    MiniTest::Case("PS2GSTextureSource", [](TestCase &tc)
    {
        tc.Run("stamp memo rehashes only the half that changed", [](TestCase &t)
        {
            GsSourceStampMemo memo;
            int texelRuns = 0, clutRuns = 0;
            uint64_t texels = 11u, palette = 7u;
            const auto hashTexels = [&] { ++texelRuns; return texels; };
            const auto hashClut = [&] { ++clutRuns; return palette; };
            const uint64_t first = memo.stamp({1u, 1u, 1u, true}, hashTexels, hashClut);
            t.IsTrue(memo.stamp({1u, 1u, 1u, true}, hashTexels, hashClut) == first, "hit");
            t.IsTrue(texelRuns == 1 && clutRuns == 1, "a hit hashes nothing");
            palette = 8u;
            const uint64_t newPalette = memo.stamp({1u, 1u, 2u, true}, hashTexels, hashClut);
            t.IsTrue(newPalette != first, "a new palette changes the stamp");
            t.IsTrue(texelRuns == 1 && clutRuns == 2, "a CLUT load leaves the texels alone");
            texels = 12u;
            t.IsTrue(memo.stamp({1u, 2u, 2u, true}, hashTexels, hashClut) != newPalette, "new texels");
            t.IsTrue(texelRuns == 2 && clutRuns == 2, "a VRAM write leaves the palette alone");
            t.IsTrue(memo.stamp({2u, 2u, 3u, false}, hashTexels, hashClut) == texels, "no CLUT mixed in");
            t.IsTrue(clutRuns == 2, "direct colour never hashes the CLUT");
        });

        tc.Run("every texel write changes the source hash in all layouts", [](TestCase &t)
        {
            const TextureLayoutCase layouts[] = {
                {0x00u, GSMem::WriteCT32}, {0x01u, GSMem::WriteCT24}, {0x02u, GSMem::WriteCT16},
                {0x0Au, GSMem::WriteCT16S}, {0x13u, GSMem::WriteP8}, {0x14u, GSMem::WriteP4},
                {0x1Bu, GSMem::WriteP8H}, {0x24u, GSMem::WriteP4HL}, {0x2Cu, GSMem::WriteP4HH},
                {0x30u, GSMem::WriteZ32}, {0x32u, GSMem::WriteZ16}};
            for (const TextureLayoutCase &layout : layouts)
                for (const uint32_t tbp0 : {0u, 37u, 0x2000u, 0x3FE0u})
                    for (const auto &[width, height] : {std::pair{128u, 64u}, std::pair{256u, 256u}})
                    {
                        const size_t unseen = countUnseenWrites(layout, tbp0, width, height);
                        t.Equals(unseen, static_cast<size_t>(0u),
                                 "unseen writes=" + std::to_string(unseen) +
                                     " psm=" + std::to_string(layout.psm) +
                                     " tbp0=" + std::to_string(tbp0) +
                                     " width=" + std::to_string(width));
                    }
        });

        tc.Run("swapping two 64-bit words changes the source hash", [](TestCase &t)
        {
            std::vector<uint8_t> vram(GSMem::MEMORY_SIZE, 0u);
            vram[0] = 1u;
            const uint64_t first = gsHashTextureSource(vram.data(), 0u, 4u, 0u, 128u, 64u);
            for (const size_t other : {size_t{8}, size_t{32}, size_t{40}})
            {
                std::swap(vram[0], vram[other]);
                t.IsTrue(gsHashTextureSource(vram.data(), 0u, 4u, 0u, 128u, 64u) != first,
                         "moved word must be seen, offset=" + std::to_string(other));
                std::swap(vram[0], vram[other]);
            }
        });

        tc.Run("writes far from the texture keep the source hash", [](TestCase &t)
        {
            std::vector<uint8_t> vram(GSMem::MEMORY_SIZE, 0u);
            const uint64_t before = gsHashTextureSource(vram.data(), 0u, 4u, 0u, 128u, 64u);
            vram[GSMem::MEMORY_SIZE / 2u] = 0xFFu;
            t.Equals(gsHashTextureSource(vram.data(), 0u, 4u, 0u, 128u, 64u), before,
                     "unrelated VRAM must not invalidate the texture");
        });
        tc.Run("T8 and T4 uploads match one write per texel for any chunking", [](TestCase &t)
        {
            for (const uint32_t rrw : {16u, 33u, 64u, 130u})
                for (const size_t chunk : {size_t{1}, size_t{7}, size_t{64}, size_t{100000}})
                {
                    const std::string label = " rrw=" + std::to_string(rrw) +
                                              " chunk=" + std::to_string(chunk);
                    const size_t t8 = countUploadMismatches(0x13u, GSMem::WriteP8, rrw, 9u, chunk);
                    const size_t t4 = countUploadMismatches(0x14u, GSMem::WriteP4, rrw, 9u, chunk);
                    t.Equals(t8, static_cast<size_t>(0u),
                             "T8 upload differs by " + std::to_string(t8) + " bytes" + label);
                    t.Equals(t4, static_cast<size_t>(0u),
                             "T4 upload differs by " + std::to_string(t4) + " bytes" + label);
                }
        });
        tc.Run("palette lookup of the index texture equals the RGBA decode", [](TestCase &t)
        {
            for (const uint8_t psm : {uint8_t{0x13u}, uint8_t{0x14u}})
                for (const uint8_t cpsm : {uint8_t{0u}, uint8_t{2u}})
                    for (const uint8_t csa : {uint8_t{0u}, uint8_t{3u}})
                        t.Equals(countPaletteMismatches(psm, cpsm, csa), static_cast<size_t>(0u),
                                 "psm=" + std::to_string(psm) + " cpsm=" + std::to_string(cpsm) +
                                     " csa=" + std::to_string(csa));
        });
    });
}
