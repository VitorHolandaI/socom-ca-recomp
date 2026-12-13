#pragma once

#include "runtime/ps2_vu1.h"

#include <cstdint>
#include <functional>

// Opt-in switches for the VU1 fast-timing experiment (see src/lib/vu/README.md).
using Vu1Call = std::function<void(VU1Interpreter &, uint8_t *)>;

// PS2X_VU1_FAST=1: run VU1 without per-register latency tracking.
bool vu1FastTimingEnabled();

// PS2X_VU1_FLAG_SHORTCUT=1: bit-exact skip of redundant FMAC flag math.
bool vu1FlagShortcutEnabled();
// PS2X_VU1_DOUBLE_FLAGS=1: bit-exact FMAC flag math without long double.
bool vu1DoubleFlagsEnabled();
// PS2X_VU1_SIMD_FLAGS=1: bit-exact FMAC flag math, four lanes at once.
bool vu1SimdFlagsEnabled();
// PS2X_VU1_LAZY_FLAGS=1: skip MAC for FMACs nothing reads.
bool vu1LazyFlagsEnabled();
// PS2X_VU1_SKIP_UNREAD_FLAGS=1: skip flag math and sticky status for unread FMACs.
bool vu1SkipUnreadFlagsEnabled();
// PS2X_VU1_LEAN_RESET=1: bit-exact skip of the XGKICK buffer zeroing.
bool vu1LeanResetEnabled();
bool vu1GpuClipEnabled();
// PS2X_VU1_NATIVE=1: vertex commands as plain C++ in the compiled path.
bool vu1NativeVerticesEnabled();
// PS2X_VU1_GPU_VERTICES=1 (with PS2X_GS_BACKEND=gl): run vertex math on GPU.
bool vu1GpuVerticesEnabled();
// PS2X_VU1_GPU_PASSES=1 (with PS2X_VU1_GPU_VERTICES=1): run op58/op46 on GPU.
bool vu1GpuPassesEnabled();

// PS2X_VU1_FAST_CHECK=1: differential oracle against the exact interpreter.
bool vu1FastCheckEnabled();

// PS2X_VU1_AOT=1: use the compiled pairs of an AOT build.
bool vu1AotEnabled();

// PS2X_VU1_AOT_CHECK=1: the oracle's copy runs compiled pairs.
bool vu1AotCheckEnabled();

// PS2X_VU0_AOT=1: use the compiled VU0 blobs (implies fast timing on VU0).
bool vu0AotEnabled();
// PS2X_VU0_FAST=1: fast timing on VU0 without compiled code.
bool vu0FastTimingEnabled();
// PS2X_VU0_AOT_CHECK=1: compare VU0 fast timing (plus compiled code when
// PS2X_VU0_AOT=1) against the exact interpreter.
bool vu0AotCheckEnabled();

// Applies the VU0 switches; call before each VU0 run.
void configureVu0(VU1Interpreter &vu0);

// Exact interpreter on `vu`, compiled fast path on a copy; logs differences in
// state and VU0 data. Example: runVu0WithAotCheck(m_vu0, data, size, pc, call);
void runVu0WithAotCheck(VU1Interpreter &vu, uint8_t *vuData, uint32_t vuDataSize,
                        uint32_t startPC, const Vu1Call &call);

// Runs `call` on `vu` as the exact interpreter (real side effects) and on a copy
// with whatever optimizations the environment asks for, then logs any difference in state, VU data memory or GIF packets.
// Example: runVu1WithFastCheck(m_vu1, data, size, [&](auto &vu, auto *mem) {...});
void runVu1WithFastCheck(VU1Interpreter &vu, uint8_t *vuData, uint32_t vuDataSize,
                         const Vu1Call &call);

// Every VU0 start goes through here, so the check covers all callers. The
// std::function is only built in check mode: this runs thousands of times.
template <typename Call>
void runVu0Program(VU1Interpreter &vu, uint8_t *vuData, uint32_t vuDataSize,
                   uint32_t startPC, const Call &call)
{
    if (!vu0AotCheckEnabled())
    {
        call(vu, vuData);
        return;
    }
    runVu0WithAotCheck(vu, vuData, vuDataSize, startPC, call);
}
