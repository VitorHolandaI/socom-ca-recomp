#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

enum VIFCmd : uint8_t
{
    VIF_NOP = 0x00,
    VIF_STCYCL = 0x01,
    VIF_OFFSET = 0x02,
    VIF_BASE = 0x03,
    VIF_ITOP = 0x04,
    VIF_STMOD = 0x05,
    VIF_MSKPATH3 = 0x06,
    VIF_MARK = 0x07,
    VIF_FLUSHE = 0x10,
    VIF_FLUSH = 0x11,
    VIF_FLUSHA = 0x13,
    VIF_MSCAL = 0x14,
    VIF_MSCALF = 0x15,
    VIF_MSCNT = 0x17,
    VIF_STMASK = 0x20,
    VIF_STROW = 0x30,
    VIF_STCOL = 0x31,
    VIF_MPG = 0x4A,
    VIF_DIRECT = 0x50,
    VIF_DIRECTHL = 0x51,
};

// The only VIF1 state that decides command lengths across blocks.
struct Vif1ScanState
{
    uint32_t cycle = 0u;           // STCYCL: CL in bits 0-7, WL in bits 8-15
    uint32_t pendingImageQwc = 0u; // rest of a DIRECT split between blocks
};

// Offset right after the command whose i bit will stall VIF1, found without
// executing the block. Mirrors PS2Memory::processVIF1Data; e.g.
// scanVif1Block(state, data, size) == 4 for a block that starts with NOP[i].
std::optional<uint32_t> scanVif1Block(Vif1ScanState &state, const uint8_t *data,
                                      uint32_t sizeBytes);

size_t ps2Vif1StalledTailSize();

// PS2X_VIF1_SCAN_CHECK=1: compare the prediction with the real VIF1 per block.
bool vif1ScanCheckEnabled();
void reportVif1Scan(std::optional<uint32_t> predicted, std::optional<uint32_t> actual);
