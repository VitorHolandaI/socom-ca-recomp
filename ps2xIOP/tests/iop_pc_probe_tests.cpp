#include "iop_compat_test_support.h"

#include "emulator/core/iop_pc_probe.h"

#include <cstring>
#include <stdexcept>

namespace
{
    using namespace iop_test;
    using namespace ps2x::iop::detail;

    void listIsParsedAndMatched()
    {
        IopPcProbe probe("46e7c, 0x47364,4769C");
        require(probe.enabled(), "a list enables the probe");
        require(probe.hit(0x46E7Cu) && probe.hit(0x47364u) && probe.hit(0x4769Cu), "listed addresses hit");
        require(!probe.hit(0x46E80u), "other addresses do not");
        require(!IopPcProbe("").enabled(), "an empty list disables the probe");
    }

    void eachAddressStopsAfterItsLimit()
    {
        IopPcProbe probe("1000", 3u);
        for (int i = 0; i < 3; ++i)
            require(probe.hit(0x1000u), "the first hits are reported");
        require(!probe.hit(0x1000u), "a hot address goes quiet after the limit");
    }

    void badAddressIsNamed()
    {
        bool threw = false;
        try
        {
            IopPcProbe probe("46e7c,zz12");
        }
        catch (const std::invalid_argument &error)
        {
            threw = std::strstr(error.what(), "zz12") != nullptr;
        }
        require(threw, "an invalid address must be quoted in the error");
    }

    void lineShowsTheRegisters()
    {
        IopCpuState cpu{};
        cpu.pc = 0x46E7Cu;
        cpu.gpr[2] = 0x15A000u;
        cpu.gpr[4] = 1u;
        cpu.gpr[31] = 0x47364u;
        require(IopPcProbe::line(cpu, 27) ==
                    "[iop-probe] pc=46E7C th=27 v0=0015A000 a0=00000001 a1=00000000 a2=00000000 a3=00000000 ra=47364",
                "the line carries thread, result, arguments and caller");
    }
}

int main()
{
    const Test tests[] = {
        {"probe list is parsed and matched", listIsParsedAndMatched},
        {"each probed address stops after its limit", eachAddressStopsAfterItsLimit},
        {"a bad probe address is named", badAddressIsNamed},
        {"probe line shows the registers", lineShowsTheRegisters},
    };
    return run(tests);
}
