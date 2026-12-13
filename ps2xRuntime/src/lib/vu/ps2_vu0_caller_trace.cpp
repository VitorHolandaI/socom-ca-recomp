#include "runtime/ps2_vu0_caller_trace.h"

#include <cstdlib>

void vu0trace::traceMicroprogramCall(uint32_t entry, uint32_t returnAddress)
{
    static const bool enabled = std::getenv("PS2X_VU0_TRACE_CALLERS") != nullptr;
    if (!enabled)
        return;
    // Only the EE thread starts VU0 microprograms, so plain statics are enough.
    static CallerHistogram histogram;
    constexpr uint64_t kCallsPerReport = 200000u;
    constexpr size_t kRowsPerReport = 24u;
    histogram.note(entry, returnAddress);
    if (histogram.total() < kCallsPerReport)
        return;
    std::fprintf(stderr, "%s\n", reportLine(histogram, kRowsPerReport).c_str());
    histogram.clear();
}
