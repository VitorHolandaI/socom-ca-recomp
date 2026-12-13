#include "iop_compat_test_support.h"

namespace
{
    using namespace iop_test;

    constexpr uint32_t kWaitSid = 0x5E3A0001u;
    constexpr uint32_t kBase = 0x10000u;
    constexpr uint32_t kCreateSema = kBase + 0x114u;
    constexpr uint32_t kSignalSema = kBase + 0x11Cu;
    constexpr uint32_t kWaitSema = kBase + 0x124u;
    constexpr uint32_t kCreateThread = kBase + 0x154u;
    constexpr uint32_t kStartThread = kBase + 0x15Cu;
    constexpr uint32_t kSleepThread = kBase + 0x164u;
    constexpr uint32_t kRegisterRpc = kBase + 0x194u;
    constexpr uint32_t kUntouchedV0 = 0x1234u;
    constexpr uint32_t kSemaZero = static_cast<uint32_t>(-419);
    constexpr uint32_t kNop = 0u;

    constexpr uint32_t jal(uint32_t target) { return 0x0C000000u | (target >> 2u); }

    void writeImports(Irx &image)
    {
        constexpr uint32_t kReturn = 0x03E00008u;
        constexpr uint32_t kOrdinal = 0x24000000u;
        image.words(0x100u, {0x41E00000u, 0u, 0x0101u, 0x65736874u, 0x0070616Du, // "thsemap"
                             kReturn, kOrdinal | 4u, kReturn, kOrdinal | 6u, kReturn, kOrdinal | 8u, 0u, 0u});
        image.words(0x140u, {0x41E00000u, 0u, 0x0101u, 0x61626874u, 0x00006573u, // "thbase"
                             kReturn, kOrdinal | 4u, kReturn, kOrdinal | 6u, kReturn, kOrdinal | 24u, 0u, 0u});
        image.words(0x180u, {0x41E00000u, 0u, 0x0101u, 0x63666973u, 0x0000646Du, // "sifcmd"
                             kReturn, kOrdinal | 17u, 0u, 0u});
    }

    // RPC server whose handler blocks in WaitSema and answers with what it
    // returned; with a signaler, a thread created at start signals the semaphore.
    Irx semaphoreWaitServer(bool withSignaler)
    {
        Irx image;
        const uint32_t createThread = withSignaler ? jal(kCreateThread) : kNop;
        const uint32_t startThread = withSignaler ? jal(kStartThread) : kNop;
        image.words(0u, {
            0x27BDFFE0u, 0xAFBF001Cu,                          // save ra
            0x3C040001u, jal(kCreateSema), 0x34840440u,        // CreateSema(0x10440)
            0x3C010001u, 0xAC220480u,                          // semaphore id -> 0x10480
            0x3C040001u, createThread, 0x34840460u,            // CreateThread(0x10460)
            0x00402021u, startThread, 0x00002821u,             // StartThread(id, 0)
            0x3C040001u, 0x34840200u,
            0x3C050000u | (kWaitSid >> 16u), 0x34A50000u | (kWaitSid & 0xFFFFu),
            0x3C060001u, 0x34C60300u,
            0x3C070001u, 0x34E70400u,
            0xAFA00010u, 0xAFA00014u, 0xAFA00018u,
            jal(kRegisterRpc), kNop,
            0x8FBF001Cu, 0x00001021u, 0x27BD0020u, 0x03E00008u, kNop,
        });
        writeImports(image);
        image.words(0x300u, {
            0x27BDFFE0u, 0xAFBF001Cu, 0xAFA50018u,             // save ra and the buffer
            0x3C040001u, 0x8C840480u,                          // a0 = semaphore id
            jal(kWaitSema), 0x24020000u | kUntouchedV0,        // v0 = marker in the delay slot
            0x8FA50018u, 0xACA20000u, 0x00A01021u,             // buffer[0] = v0, return buffer
            0x8FBF001Cu, kNop, 0x03E00008u, 0x27BD0020u,
        });
        image.words(0x380u, {
            0x3C040001u, 0x8C840480u, jal(kSignalSema), kNop,
            jal(kSleepThread), kNop, 0x08000000u | ((kBase + 0x390u) >> 2u), kNop,
        });
        image.words(0x440u, {0u, 0u, 0u, 1u});                         // empty semaphore, max 1
        image.words(0x460u, {0x02000000u, 0u, kBase + 0x380u, 0x800u, 0x20u});
        return image;
    }

    uint32_t waitReply(bool withSignaler)
    {
        Host host;
        IopSubsystem iop(host);
        semaphoreWaitServer(withSignaler).install(host);
        require(iop.loadModuleBuffer(0x1000u).startResult == 0, "wait server IRX did not start");
        require(iop.handleRpc(request(kWaitSid, 0u, 4u)).handled, "wait RPC not handled");
        return host.word(0x800u);
    }

    void nestedWaitSeesTheSignal()
    {
        require(waitReply(true) == 0u, "WaitSema in an RPC handler must wait for the signaling thread");
    }

    void nestedWaitNeverSignaled()
    {
        const uint32_t reply = waitReply(false);
        require(reply != kUntouchedV0, "WaitSema left v0 untouched");
        require(reply == kSemaZero, "an unsignaled nested WaitSema must give up with KE_SEMA_ZERO (-419)");
    }
}

int main()
{
    const Test tests[] = {
        {"nested WaitSema runs the scheduler until signaled", nestedWaitSeesTheSignal},
        {"nested WaitSema nobody signals reports KE_SEMA_ZERO", nestedWaitNeverSignaled},
    };
    return run(tests);
}
