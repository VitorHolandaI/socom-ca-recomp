#pragma once

#include <cstdint>

// FNV-1a of the whole microcode memory. tools/vu1_aot/generate.py computes the
// same value, so compiled pairs only run against the blob they came from.
inline uint64_t vu1CodeHash(const uint8_t *code, uint32_t size)
{
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t index = 0; index < size; ++index)
    {
        hash ^= code[index];
        hash *= 0x100000001B3ull;
    }
    return hash;
}
