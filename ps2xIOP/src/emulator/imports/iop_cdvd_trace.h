#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace ps2x::iop::detail
{
    // One call a module made into cdvdman, as seen by PS2X_TRACE_IOP_CDVD.
    struct CdvdImportCall
    {
        uint16_t ordinal = 0;
        uint32_t a0 = 0;
        uint32_t a1 = 0;
        uint32_t a2 = 0;
        uint32_t returnAddress = 0;
        uint32_t result = 0;
        bool handled = false;
    };

    inline const char *cdvdImportName(uint16_t ordinal)
    {
        switch (ordinal)
        {
        case 4: return "sceCdInit";
        case 5: return "sceCdStandby";
        case 6: return "sceCdRead";
        case 7: return "sceCdSeek";
        case 8: return "sceCdGetError";
        case 10: return "sceCdSearchFile";
        case 11: return "sceCdSync";
        case 12: return "sceCdGetDiskType";
        case 13: return "sceCdDiskReady";
        case 15: return "sceCdStop";
        case 28: return "sceCdStatus";
        case 37: return "sceCdCallback";
        case 50: return "sceCdSC";
        case 75: return "sceCdMmode";
        default: return nullptr;
        }
    }

    // "[iop-cdvd] sceCdRead(lsn, sectors, buffer) -> 1 ra=47D70"
    inline std::string cdvdImportTraceLine(const CdvdImportCall &call)
    {
        const char *name = cdvdImportName(call.ordinal);
        const std::string label = name != nullptr ? name : "ord" + std::to_string(call.ordinal);
        const std::string result = call.handled ? std::to_string(call.result) : "NAO TRATADO";
        char text[160];
        std::snprintf(text, sizeof(text), "[iop-cdvd] %s(%08X, %08X, %08X) -> %s ra=%05X",
                      label.c_str(), call.a0, call.a1, call.a2, result.c_str(), call.returnAddress);
        return text;
    }

    // Holds back a line equal to the previous one; modules poll sceCdSync
    // and sceCdGetError thousands of times while a read is in flight.
    class CdvdTraceRepeats
    {
    public:
        std::string next(const std::string &line)
        {
            if (line == m_last)
            {
                ++m_repeats;
                return {};
            }
            std::string out = m_repeats != 0u ? "  (repetiu " + std::to_string(m_repeats) + "x)\n" + line : line;
            m_last = line;
            m_repeats = 0u;
            return out;
        }

    private:
        std::string m_last;
        uint64_t m_repeats = 0u;
    };
}
