#pragma once

#include "runtime/ps2_vif1_stall_scan.h"
#include "runtime/ps2_vu_gs_channel.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// Consecutive VIF1 blocks handed to the worker in one command. Block limits
// are kept: a command cut off at the end of a block is dropped, not joined.
struct Vif1Segment
{
    std::vector<uint8_t> bytes;
    std::vector<uint32_t> blockSizes;
    bool stallsLast = false; // the last block ends at the command that stalls
};

// What the EE knows about VIF1 while the worker owns its registers.
struct Vif1AsyncState
{
    Vif1Segment segment;
    Vif1ScanState scan;
    bool stalled = false;
    bool eeOwnsRegs = true; // nothing pending: vif1_regs is authoritative
    // Ordered commands waiting for one shared wake-up (PS2X_VU_GS_BATCH).
    std::vector<std::function<void()>> pending;
    size_t pendingBytes = 0u;
    // Last member, so it joins before the rest is destroyed.
    VuGsChannel channel;
};

// Large enough to batch wake-ups, small enough to keep the worker busy.
inline constexpr size_t kVif1SegmentBytes = 32u * 1024u;

// Commands held back before they are posted as one.
inline constexpr size_t kVu1BatchCommands = 64u;
