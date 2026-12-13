#pragma once

#include <array>
#include <cstdint>

// PS2X_GS_TEX_SOURCE_HASH=1: reuse a decoded texture while its VRAM bytes and
// CLUT are unchanged, instead of dropping it on every VRAM write.
bool gsTextureSourceHashEnabled();

// Hash of every VRAM page the texture reads. `vram` is the full 4 MB.
// Example: gsHashTextureSource(vram, tex.tbp0, tex.tbw, tex.psm, 256, 256);
uint64_t gsHashTextureSource(const uint8_t *vram, uint32_t tbp0, uint32_t tbw,
                             uint8_t psm, uint32_t width, uint32_t height);

// Hash of the CLUT buffer for paletted formats; 0 for direct color formats.
uint64_t gsHashTextureClut(const std::array<uint16_t, 512> &clut, uint8_t psm);
