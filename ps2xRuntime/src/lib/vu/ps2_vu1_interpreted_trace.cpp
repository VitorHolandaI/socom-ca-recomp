#include "runtime/ps2_vu1_interpreted_trace.h"

#include <cstdlib>

void vu1trace::traceInterpretedPair(uint32_t pc, uint64_t compiledPairs)
{
    static const bool enabled = std::getenv("PS2X_VU1_TRACE_INTERPRETED") != nullptr;
    if (!enabled)
        return;
    // Only the VU1 worker thread gets here, so plain statics are enough.
    static InterpretedPcHistogram histogram;
    static uint64_t compiledAtLastReport = 0u;
    constexpr uint64_t kPairsPerReport = 1000000u;
    constexpr size_t kPcsPerReport = 16u;
    histogram.note(pc);
    if (histogram.total() < kPairsPerReport)
        return;
    std::fprintf(stderr, "%s\n",
                 reportLine(histogram, compiledPairs - compiledAtLastReport, kPcsPerReport).c_str());
    compiledAtLastReport = compiledPairs;
    histogram.clear();
}
