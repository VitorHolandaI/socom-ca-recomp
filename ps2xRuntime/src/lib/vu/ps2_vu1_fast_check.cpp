#include "runtime/ps2_vu1_fast_check.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    using PacketList = std::vector<std::vector<uint8_t>>;

    constexpr uint64_t kSummaryEveryRuns = 500u;
    // VU0 runs thousands of times per frame.
    constexpr uint64_t kVu0SummaryEveryRuns = 100000u;
    constexpr uint64_t kMaxDetailedReports = 10u;

    // Appends " name@byte" for the first byte where the two buffers differ.
    void noteDifference(std::string &report, const char *name,
                        const void *real, const void *shadow, size_t size)
    {
        const auto *a = static_cast<const uint8_t *>(real);
        const auto *b = static_cast<const uint8_t *>(shadow);
        if (std::memcmp(a, b, size) == 0)
            return;
        size_t first = 0;
        while (a[first] == b[first])
            ++first;
        report += std::string(" ") + name + "@" + std::to_string(first);
    }

    // " vf28.x=3f800000/3f800001": which lanes differ, real then shadow.
    void noteRegisterLanes(std::string &report, const float (&real)[32][4], const float (&shadow)[32][4])
    {
        char field[40];
        for (uint32_t lane = 0u; lane < 32u * 4u; ++lane)
        {
            uint32_t a = 0u, b = 0u;
            std::memcpy(&a, &real[lane / 4u][lane % 4u], sizeof(a));
            std::memcpy(&b, &shadow[lane / 4u][lane % 4u], sizeof(b));
            if (a == b)
                continue;
            std::snprintf(field, sizeof(field), " vf%u.%c=%08x/%08x", lane / 4u, "xyzw"[lane % 4u], a, b);
            report += field;
        }
    }

    std::string describeStateDivergence(const VU1State &real, const VU1State &shadow,
                                      bool ignoreStickyStatus = false)
    {
        std::string report;
        noteRegisterLanes(report, real.vf, shadow.vf);
        noteDifference(report, "vi", real.vi, shadow.vi, sizeof(real.vi));
        noteDifference(report, "acc", real.acc, shadow.acc, sizeof(real.acc));
        noteDifference(report, "q", &real.q, &shadow.q, sizeof(real.q));
        noteDifference(report, "p", &real.p, &shadow.p, sizeof(real.p));
        noteDifference(report, "i", &real.i, &shadow.i, sizeof(real.i));
        noteDifference(report, "pc", &real.pc, &shadow.pc, sizeof(real.pc));
        noteDifference(report, "mac", &real.mac, &shadow.mac, sizeof(real.mac));
        noteDifference(report, "clip", &real.clip, &shadow.clip, sizeof(real.clip));
        if (ignoreStickyStatus)
        {
            const uint32_t realStatus = real.status & ~0x0FC0u;
            const uint32_t shadowStatus = shadow.status & ~0x0FC0u;
            noteDifference(report, "status", &realStatus, &shadowStatus, sizeof(realStatus));
        }
        else
        {
            noteDifference(report, "status", &real.status, &shadow.status, sizeof(real.status));
        }
        return report;
    }

    std::string describePacketDivergence(const PacketList &real, const PacketList &shadow)
    {
        if (real.size() != shadow.size())
            return " packets:count " + std::to_string(real.size()) + "!=" +
                   std::to_string(shadow.size());
        for (size_t index = 0; index < real.size(); ++index)
        {
            if (real[index] != shadow[index])
                return " packet[" + std::to_string(index) + "]";
        }
        return {};
    }

    // compiledPairs == 0 means the AOT code never ran, so nothing was checked.
    void reportRun(uint64_t runs, uint64_t mismatches, uint64_t compiledPairs,
                   const std::string &divergence)
    {
        if (!divergence.empty() && mismatches <= kMaxDetailedReports)
            std::fprintf(stderr, "[vu1-check] run=%llu DIVERGENCE:%s\n",
                         static_cast<unsigned long long>(runs), divergence.c_str());
        if (runs % kSummaryEveryRuns == 0u)
            std::fprintf(stderr, "[vu1-check] runs=%llu mismatches=%llu compiled_pairs=%llu\n",
                         static_cast<unsigned long long>(runs),
                         static_cast<unsigned long long>(mismatches),
                         static_cast<unsigned long long>(compiledPairs));
    }
}

bool vu1FastTimingEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_FAST") != nullptr;
    return enabled;
}

bool vu1AotEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_AOT") != nullptr;
    return enabled;
}

bool vu1AotCheckEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_AOT_CHECK") != nullptr;
    return enabled;
}

bool vu1FlagShortcutEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_FLAG_SHORTCUT") != nullptr;
    return enabled;
}

bool vu1DoubleFlagsEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_DOUBLE_FLAGS") != nullptr;
    return enabled;
}

bool vu1SimdFlagsEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_SIMD_FLAGS") != nullptr;
    return enabled;
}

bool vu1LazyFlagsEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_LAZY_FLAGS") != nullptr;
    return enabled;
}

bool vu1SkipUnreadFlagsEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_SKIP_UNREAD_FLAGS") != nullptr;
    return enabled;
}

bool vu1LeanResetEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_LEAN_RESET") != nullptr;
    return enabled;
}

bool vu1GpuClipEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_GPU_CLIP") != nullptr;
    return enabled;
}

bool vu1NativeVerticesEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_NATIVE") != nullptr;
    return enabled;
}

bool vu1GpuVerticesEnabled()
{
    static const bool enabled = []()
    {
        const char *gv = std::getenv("PS2X_VU1_GPU_VERTICES");
        const char *gs = std::getenv("PS2X_GS_BACKEND");
        return gv != nullptr && gs != nullptr && std::strcmp(gs, "gl") == 0;
    }();
    return enabled;
}

bool vu1GpuPassesEnabled()
{
    static const bool enabled = vu1GpuVerticesEnabled() && std::getenv("PS2X_VU1_GPU_PASSES") != nullptr;
    return enabled;
}

bool vu1FastCheckEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU1_FAST_CHECK") != nullptr;
    return enabled;
}

void runVu1WithFastCheck(VU1Interpreter &vu, uint8_t *vuData, uint32_t vuDataSize,
                         const Vu1Call &call)
{
    static uint64_t runs = 0u;
    static uint64_t mismatches = 0u;
    static uint64_t compiledPairs = 0u;

    std::vector<uint8_t> shadowData(vuData, vuData + vuDataSize);
    VU1Interpreter shadow = vu;
    PacketList realPackets;
    PacketList shadowPackets;

    shadow.setFastTiming(vu1FastCheckEnabled() || vu1FastTimingEnabled());
    shadow.setCompiled(vu1AotCheckEnabled() || vu1AotEnabled());
    vu.setCompiled(false);
    shadow.setFlagShortcut(vu1FlagShortcutEnabled());
    vu.setFlagShortcut(false);
    shadow.setDoubleFlags(vu1DoubleFlagsEnabled());
    vu.setDoubleFlags(false);
    shadow.setSimdFlags(vu1SimdFlagsEnabled());
    vu.setSimdFlags(false);
    shadow.setLazyFlags(vu1LazyFlagsEnabled());
    vu.setLazyFlags(false);
    shadow.setSkipUnreadFlags(vu1SkipUnreadFlagsEnabled());
    vu.setSkipUnreadFlags(false);
    shadow.setLeanReset(vu1LeanResetEnabled());
    vu.setLeanReset(false);
    shadow.setPacketCapture(&shadowPackets, false);
    vu.setFastTiming(false);
    vu.setPacketCapture(&realPackets, true);

    call(vu, vuData);
    vu.setPacketCapture(nullptr, true);
    call(shadow, shadowData.data());
    compiledPairs += shadow.compiledPairs() - vu.compiledPairs();

    std::string divergence = describeStateDivergence(vu.state(), shadow.state(), vu1SkipUnreadFlagsEnabled());
    noteDifference(divergence, "vudata", vuData, shadowData.data(), vuDataSize);
    divergence += describePacketDivergence(realPackets, shadowPackets);

    ++runs;
    if (!divergence.empty())
        ++mismatches;
    reportRun(runs, mismatches, compiledPairs, divergence);
}

bool vu0AotEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU0_AOT") != nullptr;
    return enabled;
}

bool vu0FastTimingEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU0_FAST") != nullptr;
    return enabled;
}

bool vu0AotCheckEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU0_AOT_CHECK") != nullptr;
    return enabled;
}

void configureVu0(VU1Interpreter &vu0)
{
    vu0.setLeanReset(vu1LeanResetEnabled());
    vu0.setDoubleFlags(vu1DoubleFlagsEnabled());
    vu0.setSimdFlags(vu1SimdFlagsEnabled());
    vu0.setLazyFlags(vu1LazyFlagsEnabled());
    vu0.setSkipUnreadFlags(vu1SkipUnreadFlagsEnabled());
    // Compiled blocks only run under fast timing.
    vu0.setFastTiming(vu0AotEnabled() || vu0FastTimingEnabled());
    vu0.setCompiled(vu0AotEnabled());
}

void runVu0WithAotCheck(VU1Interpreter &vu, uint8_t *vuData, uint32_t vuDataSize,
                        uint32_t startPC, const Vu1Call &call)
{
    static uint64_t runs = 0u;
    static uint64_t mismatches = 0u;
    static uint64_t compiledPairs = 0u;

    std::vector<uint8_t> shadowData(vuData, vuData + vuDataSize);
    VU1Interpreter shadow = vu;
    // Without PS2X_VU0_AOT the copy checks fast timing alone.
    shadow.setFastTiming(true);
    shadow.setCompiled(vu0AotEnabled());
    shadow.setSkipUnreadFlags(vu1SkipUnreadFlagsEnabled());
    vu.setFastTiming(false);
    vu.setCompiled(false);
    vu.setLazyFlags(false);
    vu.setSkipUnreadFlags(false);

    call(vu, vuData);
    call(shadow, shadowData.data());
    compiledPairs += shadow.compiledPairs() - vu.compiledPairs();

    std::string divergence = describeStateDivergence(vu.state(), shadow.state(), vu1SkipUnreadFlagsEnabled());
    noteDifference(divergence, "vudata", vuData, shadowData.data(), vuDataSize);
    ++runs;
    if (!divergence.empty() && ++mismatches <= kMaxDetailedReports)
        std::fprintf(stderr, "[vu0-check] run=%llu start=0x%x end=0x%x cycles=%llu/%llu DIVERGENCE:%s\n",
                     static_cast<unsigned long long>(runs), startPC, vu.state().pc,
                     static_cast<unsigned long long>(vu.state().cycles),
                     static_cast<unsigned long long>(shadow.state().cycles), divergence.c_str());
    if (runs % kVu0SummaryEveryRuns == 0u)
        std::fprintf(stderr, "[vu0-check] runs=%llu mismatches=%llu compiled_pairs=%llu\n",
                     static_cast<unsigned long long>(runs),
                     static_cast<unsigned long long>(mismatches),
                     static_cast<unsigned long long>(compiledPairs));
}
