#pragma once

#include <cstdint>

// PS2X_VU1_DUMP_PROGS=1: records every (code hash, startPC) the VU1 runs, how
// often, how many cycles, and which opcodes execute. Output goes to
// /tmp/vu1_progs (override with PS2X_VU1_PROGS_DIR). See README.md.
namespace vu1inv
{
    bool enabled();
    // PS2X_VU0_DUMP_PROGS=1 records VU0 instead; set only one of the two keys.
    bool enabledVu0();

    // `interp` identifies which interpreter the following pairs belong to.
    void onExecute(const void *interp, const uint8_t *code, uint32_t codeSize,
                   uint32_t startPC);
    // Each resume pc is its own entry point, keyed like onExecute.
    void onResume(const void *interp, const uint8_t *code, uint32_t codeSize,
                  uint32_t pc);

    struct PairInfo
    {
        uint32_t upper;
        uint32_t lower;
        bool iBit;
        bool eBit;
        bool mBit;
        bool dBit;
        bool tBit;
    };
    void onPair(const void *interp, const PairInfo &pair);
    void onLeave(const void *interp, uint64_t cycles);
}
