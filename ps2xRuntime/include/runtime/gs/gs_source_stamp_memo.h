#pragma once

#include <array>
#include <cstdint>

// What a texture's content stamp depends on: texels follow VRAM writes, the
// palette follows CLUT loads.
struct GsStampRequest
{
    uint64_t shape = 0u;
    uint64_t vramGen = 0u;
    uint64_t clutGen = 0u;
    bool usesClut = false;
};

// Caches the two halves apart: SOCOM CA reloads the CLUT so often that 90% of
// its texture rehashes happened with VRAM untouched.
// Example: memo.stamp({shape, vramGen, clutGen, true}, hashTexels, hashClut);
class GsSourceStampMemo
{
public:
    template <typename HashTexels, typename HashClut>
    uint64_t stamp(const GsStampRequest &request, const HashTexels &hashTexels, const HashClut &hashClut)
    {
        TexelSlot &slot = m_texels[(request.shape * kSpread) >> 56];
        if (!slot.filled || slot.shape != request.shape || slot.vramGen != request.vramGen)
            slot = {true, request.shape, request.vramGen, hashTexels()};
        if (!request.usesClut)
            return slot.hash;
        if (!m_clutFilled || m_clutGen != request.clutGen)
        {
            m_clutHash = hashClut();
            m_clutGen = request.clutGen;
            m_clutFilled = true;
        }
        return slot.hash ^ (m_clutHash * kSpread);
    }

private:
    static constexpr uint64_t kSpread = 0x9E3779B97F4A7C15ull;

    struct TexelSlot
    {
        bool filled = false;
        uint64_t shape = 0u;
        uint64_t vramGen = 0u;
        uint64_t hash = 0u;
    };

    std::array<TexelSlot, 256> m_texels{};
    uint64_t m_clutGen = 0u;
    uint64_t m_clutHash = 0u;
    bool m_clutFilled = false;
};
