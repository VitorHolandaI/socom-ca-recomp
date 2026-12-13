#pragma once

// The branch dispatcher runs millions of times a second, so its tracing code is
// only entered when one of these variables is set.
// Example: static const bool probing = ps2DispatchProbesRequested(std::getenv);
template <typename EnvLookup>
bool ps2DispatchProbesRequested(const EnvLookup &lookup)
{
    constexpr const char *kProbeVariables[] = {
        "PS2X_WATCH_ADDR", "PS2X_ZAR_TRACE", "PS2X_TRACE_UPLOAD", "PS2X_TRACE_GIFCHAIN",
        "PS2X_TRACE_DISPFB", "PS2X_TRACE_OBJINIT", "PS2X_TRACE_DIVCALL", "PS2X_TRACE_EXIT",
        "PS2X_TRACE_LOADER_LOOP", "PS2X_PC_SAMPLE", "PS2X_TRACE_CALL_RING",
        "PS2X_TRACE_CALL_HIST", "PS2X_TRACE_MAIN_BODY", "PS2X_DISPATCH_STATS"};
    for (const char *name : kProbeVariables)
    {
        if (lookup(name) != nullptr)
            return true;
    }
    return false;
}
