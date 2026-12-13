#include "iop_compat_test_support.h"

namespace
{
    using namespace iop_test;

    constexpr uint32_t kOtherSid = 0x5E3A0004u;
    constexpr uint32_t kBase = 0x10000u;
    constexpr uint32_t kRegisterRpc = kBase + 0x194u;
    constexpr uint32_t kGetOtherData = kBase + 0x19Cu;
    constexpr uint32_t kNop = 0u;
    constexpr uint32_t kReply = 0x800u;
    constexpr uint32_t kEeSource = 0x8000u;
    constexpr uint32_t kIopDestination = kBase + 0x420u;

    constexpr uint32_t jal(uint32_t target) { return 0x0C000000u | (target >> 2u); }

    // Start calls sceSifGetOtherData(rd, eeSource, 0x10420, 16, 0) and leaves
    // the result and rd's src/dest/size at 0x10400 for the RPC to return.
    Irx otherDataReader(uint32_t eeSource)
    {
        Irx image;
        image.words(0u, {
            0x27BDFFC0u, 0xAFBF003Cu,
            0x27A40018u,                                           // a0 = rd
            0x3C050000u | (eeSource >> 16u), 0x34A50000u | (eeSource & 0xFFFFu),
            0x3C060001u, 0x34C60420u, 0x24070010u, 0xAFA00010u,
            jal(kGetOtherData), kNop,
            0x3C080001u, 0xAD020400u,
            0x8FA90028u, kNop, 0xAD090404u,                        // rd.src
            0x8FA9002Cu, kNop, 0xAD090408u,                        // rd.dest
            0x8FA90030u, kNop, 0xAD09040Cu,                        // rd.size
            0x3C040001u, 0x34840200u,
            0x3C050000u | (kOtherSid >> 16u), 0x34A50000u | (kOtherSid & 0xFFFFu),
            0x3C060001u, 0x34C60300u,
            0x3C070001u, 0x34E70400u,
            0xAFA00010u, 0xAFA00014u, 0xAFA00018u,
            jal(kRegisterRpc), kNop,
            0x8FBF003Cu, 0x00001021u, 0x27BD0040u, 0x03E00008u, kNop,
        });
        image.words(0x180u, {0x41E00000u, 0u, 0x0101u, 0x63666973u, 0x0000646Du, // "sifcmd"
                             0x03E00008u, 0x24000000u | 17u,
                             0x03E00008u, 0x24000000u | 23u, 0u, 0u});
        image.words(0x300u, {0x03E00008u, 0x00A01021u});  // return the buffer
        image.words(0x420u, {0xEEEEEEEEu, 0xEEEEEEEEu, 0xEEEEEEEEu, 0xEEEEEEEEu});
        return image;
    }

    void eeBytesReachIopMemory()
    {
        Host host;
        const uint32_t vagHeader[4] = {0x70474156u, 0x11111111u, 0x22222222u, 0x33333333u};
        require(host.writeGuest(kEeSource, vagHeader, sizeof(vagHeader)), "EE source does not fit");
        IopSubsystem iop(host);
        otherDataReader(kEeSource).install(host);
        require(iop.loadModuleBuffer(0x1000u).startResult == 0, "reader IRX did not start");
        require(iop.handleRpc(request(kOtherSid, 0u, 0x30u)).handled, "reader RPC not handled");
        require(host.word(kReply) == 0u, "sceSifGetOtherData must return 0");
        require(host.word(kReply + 4u) == kEeSource, "rd.src must be the EE address");
        require(host.word(kReply + 8u) == kIopDestination, "rd.dest must be the IOP address");
        require(host.word(kReply + 12u) == 16u, "rd.size must be the byte count");
        for (uint32_t i = 0u; i < 4u; ++i)
            require(host.word(kReply + 0x20u + 4u * i) == vagHeader[i], "EE bytes must be copied to the IOP");
    }

    void unreadableSourceFailsInsteadOfFakingData()
    {
        Host host;
        IopSubsystem iop(host);
        otherDataReader(0x7FFF0000u).install(host);
        require(iop.loadModuleBuffer(0x1000u).startResult == 0, "reader IRX did not start");
        require(iop.handleRpc(request(kOtherSid, 0u, 0x30u)).handled, "reader RPC not handled");
        require(static_cast<int32_t>(host.word(kReply)) < 0, "an unreadable EE address must be an error");
        require(host.word(kReply + 0x20u) == 0xEEEEEEEEu, "the destination must stay untouched");
    }
}

int main()
{
    const Test tests[] = {
        {"sceSifGetOtherData copies EE bytes into IOP memory", eeBytesReachIopMemory},
        {"an unreadable EE source fails instead of faking data", unreadableSourceFailsInsteadOfFakingData},
    };
    return run(tests);
}
