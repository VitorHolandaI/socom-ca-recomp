#include "iop_compat_test_support.h"

namespace
{
    using namespace iop_test;

    constexpr uint32_t kLoadSid = 0x5E3A0003u;
    constexpr uint32_t kBase = 0x10000u;
    constexpr uint32_t kRegisterRpc = kBase + 0x194u;
    constexpr uint32_t kNop = 0u;
    constexpr uint32_t kReply = 0x800u;
    constexpr uint32_t kStaleRegister = 0x240AFFFFu; // addiu t2, zero, -1
    constexpr uint32_t kLoadLeft = 0x892A0003u;      // lwl t2, 3(t1)
    constexpr uint32_t kLoadRight = 0x992A0000u;     // lwr t2, 0(t1)

    constexpr uint32_t jal(uint32_t target) { return 0x0C000000u | (target >> 2u); }

    // Start reads the word at the odd address 0x10441 with both orders of
    // the lwl/lwr pair and leaves the two results in the RPC buffer.
    Irx unalignedReader()
    {
        Irx image;
        image.words(0u, {
            0x27BDFFE0u, 0xAFBF001Cu,                              // save ra
            0x3C080001u, 0x35090441u,                              // t1 = 0x10441
            kStaleRegister, kLoadLeft, kLoadRight, kNop, 0xAD0A0400u,
            kStaleRegister, kLoadRight, kLoadLeft, kNop, 0xAD0A0404u,
            0x3C040001u, 0x34840200u,
            0x3C050000u | (kLoadSid >> 16u), 0x34A50000u | (kLoadSid & 0xFFFFu),
            0x3C060001u, 0x34C60300u,
            0x3C070001u, 0x34E70400u,
            0xAFA00010u, 0xAFA00014u, 0xAFA00018u,
            jal(kRegisterRpc), kNop,
            0x8FBF001Cu, 0x00001021u, 0x27BD0020u, 0x03E00008u, kNop,
        });
        image.words(0x180u, {0x41E00000u, 0u, 0x0101u, 0x63666973u, 0x0000646Du, // "sifcmd"
                             0x03E00008u, 0x24000000u | 17u, 0u, 0u});
        image.words(0x300u, {0x03E00008u, 0x00A01021u});  // return the buffer
        image.words(0x440u, {0x44332211u, 0x88776655u});
        return image;
    }

    void pairedLoadsMergeIntoOneWord()
    {
        Host host;
        IopSubsystem iop(host);
        unalignedReader().install(host);
        require(iop.loadModuleBuffer(0x1000u).startResult == 0, "unaligned reader IRX did not start");
        require(iop.handleRpc(request(kLoadSid, 0u, 8u)).handled, "reader RPC not handled");
        require(host.word(kReply) == 0x55443322u, "lwl then lwr must read the whole unaligned word");
        require(host.word(kReply + 4u) == 0x55443322u, "lwr then lwl must read the whole unaligned word");
    }
}

int main()
{
    const Test tests[] = {
        {"back-to-back lwl/lwr see each other's pending load", pairedLoadsMergeIntoOneWord},
    };
    return run(tests);
}
