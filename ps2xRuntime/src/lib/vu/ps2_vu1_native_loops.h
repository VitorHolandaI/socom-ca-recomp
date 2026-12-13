#pragma once

#include "runtime/ps2_vu1_native.h"

// Loop halves of commands 10, 18, 26 and 122, entered with vi3, vi4 and vi9
// set; ps2_vu1_native_variants.cpp enters them from other streams.
namespace vu1native::loops
{
    void transform(VU1State &state, uint8_t *vuData, uint32_t dataSize);
    void fog(VU1State &state, uint8_t *vuData, uint32_t dataSize);
    void light(VU1State &state, uint8_t *vuData, uint32_t dataSize);
    void clampStream(VU1State &state, uint8_t *vuData, uint32_t dataSize);

    std::optional<uint32_t> transformCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize,
                                            int32_t vertices);
    std::optional<uint32_t> fogCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize,
                                      int32_t vertices);
    std::optional<uint32_t> lightCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize,
                                        int32_t vertices);
    std::optional<uint32_t> clampCycles(const VU1State &state, const uint8_t *vuData, uint32_t dataSize,
                                        int32_t vertices);
}
