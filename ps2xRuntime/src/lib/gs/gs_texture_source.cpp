#include "runtime/gs/gs_texture_source.h"
#include "runtime/gs/ps2_gs_memory.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace
{
    constexpr uint32_t kBytesPerBlock = 256u;

    struct PageExtent
    {
        uint32_t width;
        uint32_t height;
    };

    // Pixels covered by one 8 KB page in each storage layout.
    PageExtent pageExtentFor(uint8_t psm)
    {
        switch (static_cast<GSMem::PixelStorageMode>(psm))
        {
        case GSMem::C16:
        case GSMem::C16S:
        case GSMem::Z16:
        case GSMem::Z16S:
            return {64u, 64u};
        case GSMem::P8:
            return {128u, 64u};
        case GSMem::P4:
            return {128u, 128u};
        default:
            return {64u, 32u};
        }
    }

    constexpr uint32_t kHashLanes = 4u;
    constexpr uint64_t kHashPrime = 0x100000001B3ull;

    uint64_t mixWord(uint64_t hash, uint64_t word)
    {
        hash = (hash ^ word) * kHashPrime;
        return hash ^ (hash >> 29);
    }

    // `length` and `offset` are page multiples; the range wraps at 4 MB.
    // Four chains, because a single one stalls on the multiply latency.
    uint64_t mixRange(uint64_t hash, const uint8_t *vram, uint32_t offset, uint32_t length)
    {
        uint64_t lanes[kHashLanes] = {hash, ~hash, hash << 1, hash >> 1};
        uint64_t words[kHashLanes];
        for (uint32_t done = 0u; done < length; done += sizeof(words))
        {
            std::memcpy(words, vram + ((offset + done) & (GSMem::MEMORY_SIZE - 1u)), sizeof(words));
            for (uint32_t lane = 0u; lane < kHashLanes; ++lane)
                lanes[lane] = mixWord(lanes[lane], words[lane]);
        }
        for (uint32_t lane = 1u; lane < kHashLanes; ++lane)
            lanes[0] = mixWord(lanes[0], lanes[lane]);
        return lanes[0];
    }
}

bool gsTextureSourceHashEnabled()
{
    static const bool enabled = std::getenv("PS2X_GS_TEX_SOURCE_HASH") != nullptr;
    return enabled;
}

uint64_t gsHashTextureSource(const uint8_t *vram, uint32_t tbp0, uint32_t tbw,
                             uint8_t psm, uint32_t width, uint32_t height)
{
    const PageExtent page = pageExtentFor(psm);
    const uint32_t pagesPerBufferRow = std::max(1u, tbw * 64u / page.width);
    const uint32_t columns = (width + page.width - 1u) / page.width;
    const uint32_t rows = (height + page.height - 1u) / page.height;
    const uint32_t pageBytes = GSMem::TexturePageCache::kPageSize;
    // An unaligned base swizzles across both edges of its page, so start at the
    // page boundary and cover one more page per row.
    const uint32_t baseBlock = tbp0 - (tbp0 % 32u);
    const uint32_t rowBytes = (columns + ((tbp0 % 32u) != 0u ? 1u : 0u)) * pageBytes;
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t row = 0u; row < rows; ++row)
        hash = mixRange(hash, vram, baseBlock * kBytesPerBlock + row * pagesPerBufferRow * pageBytes,
                        rowBytes);
    return hash;
}

uint64_t gsHashTextureClut(const std::array<uint16_t, 512> &clut, uint8_t psm)
{
    switch (static_cast<GSMem::PixelStorageMode>(psm))
    {
    case GSMem::P8:
    case GSMem::P4:
    case GSMem::P8H:
    case GSMem::P4HL:
    case GSMem::P4HH:
        break;
    default:
        return 0u;
    }
    uint64_t hash = 0xCBF29CE484222325ull;
    for (const uint16_t entry : clut)
        hash = (hash ^ entry) * 0x100000001B3ull;
    return hash;
}
