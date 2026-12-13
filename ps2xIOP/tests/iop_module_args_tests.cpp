#include "iop_compat_test_support.h"

#include <cstdio>
#include <string_view>

namespace
{
    using namespace iop_test;

    constexpr uint32_t kArgsSid = 0x5E3A0002u;
    constexpr uint32_t kBase = 0x10000u;
    constexpr uint32_t kRegisterRpc = kBase + 0x194u;
    constexpr uint32_t kNop = 0u;
    constexpr uint32_t kReply = 0x800u;

    constexpr uint32_t jal(uint32_t target) { return 0x0C000000u | (target >> 2u); }

    constexpr uint32_t kLoadUnalignedLow = 0x992A0000u;  // lwr t2, 0(t1)
    constexpr uint32_t kLoadUnalignedHigh = 0x892A0003u; // lwl t2, 3(t1)

    // Start records argc and the first four bytes of argv[0..2] in the RPC
    // buffer; the RPC handler hands that buffer back so the test can read
    // IOP RAM. Strings are unaligned, hence lwr/lwl.
    Irx argumentRecorder()
    {
        Irx image;
        image.words(0u, {
            0x27BDFFE0u, 0xAFBF001Cu,                              // save ra
            0x3C080001u, 0xAD040400u,                              // buffer[0] = argc
            0x8CA90000u, kNop, 0xAD090404u,                        // buffer[1] = argv[0]
            kLoadUnalignedLow, kLoadUnalignedHigh, kNop, 0xAD0A0408u, // buffer[2] = *argv[0]
            0x28810003u, 0x1420000Du, kNop,                        // argc < 3: skip argv[1..2]
            0x8CA90004u, kNop,
            kLoadUnalignedLow, kLoadUnalignedHigh, kNop, 0xAD0A040Cu, // buffer[3] = *argv[1]
            0x8CA90008u, kNop,
            kLoadUnalignedLow, kLoadUnalignedHigh, kNop, 0xAD0A0410u, // buffer[4] = *argv[2]
            0x3C040001u, 0x34840200u,
            0x3C050000u | (kArgsSid >> 16u), 0x34A50000u | (kArgsSid & 0xFFFFu),
            0x3C060001u, 0x34C60300u,
            0x3C070001u, 0x34E70400u,
            0xAFA00010u, 0xAFA00014u, 0xAFA00018u,
            jal(kRegisterRpc), kNop,
            0x8FBF001Cu, 0x00001021u, 0x27BD0020u, 0x03E00008u, kNop,
        });
        image.words(0x180u, {0x41E00000u, 0u, 0x0101u, 0x63666973u, 0x0000646Du, // "sifcmd"
                             0x03E00008u, 0x24000000u | 17u, 0u, 0u});
        image.words(0x300u, {0x03E00008u, 0x00A01021u});  // return the buffer
        return image;
    }

    uint32_t fourChars(std::string_view text)
    {
        uint32_t value = 0u;
        std::memcpy(&value, text.data(), sizeof(value));
        return value;
    }

    void requireWord(const Host &host, uint32_t address, uint32_t expected, const std::string &what)
    {
        const uint32_t actual = host.word(address);
        if (actual == expected)
            return;
        char values[64];
        std::snprintf(values, sizeof(values), ": 0x%08X, esperado 0x%08X", actual, expected);
        throw std::runtime_error(what + values);
    }

    void startReceivesArgcAndArgv()
    {
        Host host;
        IopSubsystem iop(host);
        argumentRecorder().install(host);
        constexpr std::string_view kArguments("stream_priority=18\0debug=1\0", 27u);
        require(iop.loadModuleBuffer(0x1000u, kArguments.data(), static_cast<uint32_t>(kArguments.size()))
                        .startResult == 0,
                "argument recorder IRX did not start");
        require(iop.handleRpc(request(kArgsSid, 0u, 20u)).handled, "recorder RPC not handled");
        requireWord(host, kReply, 3u, "argc must count the module path plus two arguments");
        require(host.word(kReply + 4u) != 0u, "argv[0] must be a pointer");
        requireWord(host, kReply + 8u, fourChars("buff"), "argv[0] must be the module path");
        requireWord(host, kReply + 12u, fourChars("stre"), "argv[1] must point at the first argument");
        requireWord(host, kReply + 16u, fourChars("debu"), "argv[2] must point at the second argument");
    }

    void startWithoutArgumentsStillGetsThePath()
    {
        Host host;
        IopSubsystem iop(host);
        argumentRecorder().install(host);
        require(iop.loadModuleBuffer(0x1000u).startResult == 0, "argument recorder IRX did not start");
        require(iop.handleRpc(request(kArgsSid, 0u, 20u)).handled, "recorder RPC not handled");
        requireWord(host, kReply, 1u, "argc must be 1 when there are no arguments");
        requireWord(host, kReply + 8u, fourChars("buff"), "argv[0] must be the module path");
    }
}

int main()
{
    const Test tests[] = {
        {"module start receives argc and an argv of C strings", startReceivesArgcAndArgv},
        {"module start without arguments still gets its path", startWithoutArgumentsStillGetsThePath},
    };
    return run(tests);
}
