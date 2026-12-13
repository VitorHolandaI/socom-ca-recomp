#include "iop_compat_test_support.h"

#include "emulator/imports/iop_cdvd_trace.h"

namespace
{
    using namespace iop_test;
    using namespace ps2x::iop::detail;

    void lineNamesTheCallAndItsResult()
    {
        const CdvdImportCall read{6u, 0x1B5C0u, 16u, 0x150000u, 0x47D70u, 1u, true};
        require(cdvdImportTraceLine(read) ==
                    "[iop-cdvd] sceCdRead(0001B5C0, 00000010, 00150000) -> 1 ra=47D70",
                "a known ordinal is printed by name with arguments, result and caller");
        const CdvdImportCall unknown{39u, 0u, 0u, 0u, 0x466F8u, 0u, false};
        require(cdvdImportTraceLine(unknown) ==
                    "[iop-cdvd] ord39(00000000, 00000000, 00000000) -> NAO TRATADO ra=466F8",
                "an unhandled ordinal says so instead of showing a stale result");
    }

    void repeatsCollapse()
    {
        CdvdTraceRepeats repeats;
        require(repeats.next("a") == "a", "the first line is printed");
        require(repeats.next("a").empty() && repeats.next("a").empty(), "identical polls are held back");
        require(repeats.next("b") == "  (repetiu 2x)\nb", "the next different line reports the repeats");
    }
}

int main()
{
    const Test tests[] = {
        {"cdvdman trace line names the call and its result", lineNamesTheCallAndItsResult},
        {"repeated cdvdman polls collapse into a count", repeatsCollapse},
    };
    return run(tests);
}
