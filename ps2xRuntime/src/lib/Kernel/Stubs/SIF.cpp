#include "Common.h"
#include "SIF.h"
#include "../Syscalls/RPC.h"
#include "../../ps2_iop_transport.h"
#include "runtime/ps2_address.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <istream>
#include <limits>
#include <mutex>
#include <ostream>
#include <unordered_map>
#include <vector>

namespace ps2_stubs
{
    void sceSifCmdIntrHdlr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSifCmdIntrHdlr", rdram, ctx, runtime);
    }

    void sceSifLoadModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifLoadModule(rdram, ctx, runtime);
    }

    void sceSifSendCmd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t srcAddr = getRegU32(ctx, 7); // $a3
        const uint32_t dstAddr = readStackU32(rdram, ctx, 16);
        const uint32_t size = readStackU32(rdram, ctx, 20);
        if (size != 0u && srcAddr != 0u && dstAddr != 0u)
        {
            std::vector<uint8_t> payload(size);
            bool valid = runtime != nullptr;
            for (uint32_t i = 0; i < size; ++i)
            {
                const uint8_t *src = getConstMemPtr(rdram, srcAddr + i);
                if (!src)
                {
                    valid = false;
                    break;
                }
                payload[i] = *src;
            }
            if (!valid || !runtime->writeIopMemory(dstAddr, payload.data(), payload.size()))
            {
                setReturnS32(ctx, 0);
                return;
            }
        }

        setReturnS32(ctx, 1);
    }

    namespace
    {
        struct Ps2SifDmaTransfer
        {
            uint32_t src = 0;
            uint32_t dest = 0;
            int32_t size = 0;
            int32_t attr = 0;
        };
        static_assert(sizeof(Ps2SifDmaTransfer) == 16u, "Unexpected SIF DMA descriptor size");

        std::mutex g_sifDmaTransferMutex;
        uint32_t g_nextSifDmaTransferId = 1u;
        std::mutex g_sifCmdStateMutex;
        std::unordered_map<uint32_t, uint32_t> g_sifRegs;
        std::unordered_map<uint32_t, uint32_t> g_sifSregs;
        struct SifCmdHandler
        {
            uint32_t function = 0u;
            uint32_t argument = 0u;
        };

        std::unordered_map<uint32_t, SifCmdHandler> g_sifCmdHandlers;
        uint32_t g_sifCmdBuffer = 0u;
        uint32_t g_sifSysCmdBuffer = 0u;
        bool g_sifCmdInitialized = false;
        uint32_t g_sifGetRegLogCount = 0u;
        uint32_t g_sifSetRegLogCount = 0u;

        constexpr uint32_t kSifRegBootStatus = 0x4u;
        constexpr uint32_t kSifRegMainAddr = 0x80000000u;
        constexpr uint32_t kSifRegSubAddr = 0x80000001u;
        constexpr uint32_t kSifRegMsCom = 0x80000002u;
        constexpr uint32_t kSifBootReadyMask = 0x00020000u;

        void seedDefaultSifRegsLocked()
        {
            g_sifRegs.clear();
            g_sifSregs.clear();
            g_sifCmdHandlers.clear();
            g_sifCmdBuffer = 0u;
            g_sifSysCmdBuffer = 0u;
            g_sifCmdInitialized = false;
            g_sifGetRegLogCount = 0u;
            g_sifSetRegLogCount = 0u;

            g_sifRegs[kSifRegBootStatus] = kSifBootReadyMask;
            g_sifRegs[kSifRegMainAddr] = 0u;
            g_sifRegs[kSifRegSubAddr] = 0u;
            g_sifRegs[kSifRegMsCom] = 0u;
        }

        bool shouldTraceSifReg(uint32_t reg)
        {
            switch (reg)
            {
            case 0x2u:
            case 0x4u:
            case 0x80000000u:
            case 0x80000001u:
            case 0x80000002u:
                return true;
            default:
                return false;
            }
        }

        struct SifStateInitializer
        {
            SifStateInitializer()
            {
                std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
                seedDefaultSifRegsLocked();
            }
        } g_sifStateInitializer;

        uint32_t allocateSifDmaTransferId()
        {
            std::lock_guard<std::mutex> lock(g_sifDmaTransferMutex);
            uint32_t id = g_nextSifDmaTransferId++;
            if (id == 0u)
            {
                id = g_nextSifDmaTransferId++;
            }
            return id;
        }

        bool isCopyableGuestAddress(uint32_t addr)
        {
            if (Ps2AddressInRange(addr, PS2_SCRATCHPAD_BASE, PS2_SCRATCHPAD_SIZE))
            {
                return true;
            }

            if (addr < PS2_EE_UNCACHED_RAM_MIRROR_BASE)
            {
                return true;
            }

            if (Ps2IsUncachedRamMirrorAddress(addr))
            {
                return true;
            }

            if (Ps2IsKseg01Address(addr))
            {
                return true;
            }

            return false;
        }

        bool canAccessEeRange(const uint8_t *rdram, uint32_t address, uint32_t sizeBytes)
        {
            if (!rdram)
            {
                return false;
            }
            if (sizeBytes == 0u)
            {
                return true;
            }
            if (sizeBytes - 1u > std::numeric_limits<uint32_t>::max() - address)
            {
                return false;
            }
            for (uint32_t i = 0u; i < sizeBytes; ++i)
            {
                const uint32_t byteAddress = address + i;
                if (!isCopyableGuestAddress(byteAddress) || getConstMemPtr(rdram, byteAddress) == nullptr)
                {
                    return false;
                }
            }
            return true;
        }

        bool readEeRange(const uint8_t *rdram, uint32_t address, void *destination, uint32_t sizeBytes)
        {
            if ((!destination && sizeBytes != 0u) || !canAccessEeRange(rdram, address, sizeBytes))
                return false;
            auto *bytes = static_cast<uint8_t *>(destination);
            for (uint32_t i = 0u; i < sizeBytes; ++i)
            {
                const uint8_t *source = getConstMemPtr(rdram, address + i);
                if (!source)
                    return false;
                bytes[i] = *source;
            }
            return true;
        }

        bool writeEeRange(uint8_t *rdram, uint32_t address, const void *source, uint32_t sizeBytes)
        {
            if ((!source && sizeBytes != 0u) || !canAccessEeRange(rdram, address, sizeBytes))
                return false;
            ps2TraceGuestRangeWrite(rdram, address, sizeBytes, "SIF IOP-to-EE DMA", nullptr);
            const auto *bytes = static_cast<const uint8_t *>(source);
            for (uint32_t i = 0u; i < sizeBytes; ++i)
            {
                uint8_t *destination = getMemPtr(rdram, address + i);
                if (!destination)
                    return false;
                *destination = bytes[i];
            }
            return true;
        }
    }

    void resetSifState()
    {
        std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
        seedDefaultSifRegsLocked();
    }

    bool dispatchSifCommand(uint8_t *rdram,
                            PS2Runtime *runtime,
                            uint32_t commandId,
                            const void *packet,
                            size_t packetSize) noexcept
    {
        if (!rdram || !runtime || !packet || packetSize < 16u || packetSize > 112u)
            return false;

        SifCmdHandler registered{};
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            const auto handler = g_sifCmdHandlers.find(commandId);
            if (handler == g_sifCmdHandlers.end() || handler->second.function == 0u)
                return false;
            registered = handler->second;
        }

        if (!runtime->hasFunction(registered.function))
            return false;

        const uint32_t packetAddress = runtime->guestMalloc(static_cast<uint32_t>(packetSize), 16u);
        if (packetAddress == 0u)
            return false;

        uint8_t *const first = getMemPtr(rdram, packetAddress);
        uint8_t *const last = getMemPtr(rdram, packetAddress + static_cast<uint32_t>(packetSize - 1u));
        if (!first || !last || last < first || static_cast<size_t>(last - first) != packetSize - 1u)
        {
            runtime->guestFree(packetAddress);
            return false;
        }

        ps2TraceGuestRangeWrite(rdram, packetAddress, static_cast<uint32_t>(packetSize), "SIF command packet", nullptr);
        std::memcpy(first, packet, packetSize);

        try
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::SifCommand;
            invocation.tag = commandId;
            invocation.context = runtime->cpu();
            invocation.context.pc = registered.function;
            SET_GPR_U32(&invocation.context, 4, packetAddress);
            SET_GPR_U32(&invocation.context, 5, registered.argument);
            SET_GPR_U32(&invocation.context, 6, 0u);
            SET_GPR_U32(&invocation.context, 7, 0u);
            SET_GPR_U32(&invocation.context, 29, 0u);
            SET_GPR_U32(&invocation.context, 31, 0u);
            invocation.onComplete = [runtime, packetAddress](const R5900Context &, R5900Context &)
            {
                runtime->guestFree(packetAddress);
            };
            runtime->eeScheduler().queueInvocation(std::move(invocation));
            return true;
        }
        catch (...)
        {
            runtime->guestFree(packetAddress);
            return false;
        }
    }

    void sceSifAddCmdHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t cid = getRegU32(ctx, 4);
        const uint32_t handler = getRegU32(ctx, 5);
        const uint32_t argument = getRegU32(ctx, 6);
        std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
        g_sifCmdHandlers[cid] = SifCmdHandler{handler, argument};
        std::cerr << "[sif-cmd] add handler cid=0x" << std::hex << cid
                  << " fn=0x" << handler << " arg=0x" << argument << std::dec << std::endl;
        setReturnS32(ctx, 0);
    }

    void sceSifAllocIopHeap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        const uint32_t reqSize = getRegU32(ctx, 4);
        setReturnU32(ctx, runtime ? runtime->allocateIopMemory(reqSize, 64u) : 0u);
    }

    void sceSifAllocSysMemory(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        const uint32_t size = getRegU32(ctx, 5);
        setReturnU32(ctx, runtime ? runtime->allocateIopMemory(size, 64u) : 0u);
    }

    void sceSifBindRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifBindRpc(rdram, ctx, runtime);
    }

    void sceSifCheckStatRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifCheckStatRpc(rdram, ctx, runtime);
    }

    void sceSifDmaStat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;
        (void)getRegU32(ctx, 4); // trid

        // Transfers are applied immediately by sceSifSetDma in this runtime.
        setReturnS32(ctx, -1);
    }

    void sceSifExecRequest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifExitCmd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
        seedDefaultSifRegsLocked();
        setReturnS32(ctx, 0);
    }

    void sceSifExitRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifFreeIopHeap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        const uint32_t addr = getRegU32(ctx, 4);
        setReturnS32(ctx, runtime && runtime->freeIopMemory(addr) ? 0 : -1);
    }

    void sceSifFreeSysMemory(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        const uint32_t addr = getRegU32(ctx, 4);
        setReturnS32(ctx, runtime && runtime->freeIopMemory(addr) ? 0 : -1);
    }

    void sceSifGetDataTable(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
        setReturnU32(ctx, g_sifCmdBuffer);
    }

    void sceSifGetIopAddr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnU32(ctx, getRegU32(ctx, 4));
    }

    void sceSifGetNextRequest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifGetOtherData(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t rdAddr = getRegU32(ctx, 4);
        const uint32_t srcAddr = getRegU32(ctx, 5);
        const uint32_t dstAddr = getRegU32(ctx, 6);
        const int32_t sizeSigned = static_cast<int32_t>(getRegU32(ctx, 7));

        if (sizeSigned <= 0)
        {
            setReturnS32(ctx, 0);
            return;
        }

        const uint32_t size = static_cast<uint32_t>(sizeSigned);
        if (size > PS2_RAM_SIZE)
        {
            static uint32_t warnCount = 0;
            if (warnCount < 32u)
            {
                std::cerr << "sceSifGetOtherData rejected oversized transfer size=0x"
                          << std::hex << size << std::dec << std::endl;
                ++warnCount;
            }
            setReturnS32(ctx, -1);
            return;
        }

        if (runtime)
        {
            PS2IopTransport::notifyTransfer(runtime, rdram, {
                                                                ps2x::iop::SifTransferKind::GetOtherData,
                                                                ps2x::iop::SifTransferPhase::BeforeCopy,
                                                                srcAddr,
                                                                dstAddr,
                                                                size,
                                                            });
        }

        std::vector<uint8_t> payload(size);
        if (!runtime || !runtime->isIopMemoryRange(srcAddr, size) ||
            !canAccessEeRange(rdram, dstAddr, size) ||
            !runtime->readIopMemory(srcAddr, payload.data(), payload.size()) ||
            !writeEeRange(rdram, dstAddr, payload.data(), size))
        {
            static uint32_t warnCount = 0;
            if (warnCount < 32u)
            {
                PS2_IF_AGRESSIVE_LOGS({
                    std::cerr << "sceSifGetOtherData copy failed src=0x" << std::hex << srcAddr
                              << " dst=0x" << dstAddr
                              << " size=0x" << size
                              << std::dec << std::endl;
                });
                ++warnCount;
            }
            setReturnS32(ctx, -1);
            return;
        }

        // SifRpcReceiveData_t keeps src/dest/size at offsets 0x10/0x14/0x18.
        if (uint8_t *rd = getMemPtr(rdram, rdAddr))
        {
            std::memcpy(rd + 0x10u, &srcAddr, sizeof(srcAddr));
            std::memcpy(rd + 0x14u, &dstAddr, sizeof(dstAddr));
            std::memcpy(rd + 0x18u, &size, sizeof(size));
        }

        if (runtime)
        {
            PS2IopTransport::notifyTransfer(runtime, rdram, {
                                                                ps2x::iop::SifTransferKind::GetOtherData,
                                                                ps2x::iop::SifTransferPhase::AfterCopy,
                                                                srcAddr,
                                                                dstAddr,
                                                                size,
                                                            });
        }

        setReturnS32(ctx, 0);
    }

    void sceSifGetReg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t reg = getRegU32(ctx, 4);
        uint32_t value = 0u;
        bool shouldLog = false;
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            auto it = g_sifRegs.find(reg);
            if (it != g_sifRegs.end())
            {
                value = it->second;
            }
            shouldLog = shouldTraceSifReg(reg) && g_sifGetRegLogCount < 128u;
            if (shouldLog)
            {
                ++g_sifGetRegLogCount;
            }
        }

        // Register 4 carries the SIF DMA status. sceSifSetDma completes
        // synchronously here, so the channel is never busy and the "DMA done"
        // bit (bit 18, polled by the loader's hand-off loop at 0x182470) is
        // always set.
        if (reg == 0x4u)
        {
            value |= 0x40000u;
        }
        if (shouldLog)
        {
            PS2_IF_AGRESSIVE_LOGS({
                auto flags = std::cerr.flags();
                std::cerr << "[sceSifGetReg] reg=0x" << std::hex << reg
                          << " value=0x" << value
                          << " pc=0x" << (ctx ? ctx->pc : 0u)
                          << " ra=0x" << (ctx ? getRegU32(ctx, 31) : 0u)
                          << std::dec << std::endl;
                std::cerr.flags(flags);
            });
        }
        setReturnU32(ctx, value);
    }

    void sceSifGetSreg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t reg = getRegU32(ctx, 4);
        uint32_t value = 0u;
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            auto it = g_sifSregs.find(reg);
            if (it != g_sifSregs.end())
            {
                value = it->second;
            }
        }
        setReturnU32(ctx, value);
    }

    void sceSifInitCmd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
        g_sifCmdInitialized = true;
        setReturnS32(ctx, 0);
    }

    void sceSifInitIopHeap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // The physical IOP allocator is initialized by IopSubsystem::reset().
        setReturnS32(ctx, 0);
    }

    void sceSifInitRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifInitRpc(rdram, ctx, runtime);
    }

    void sceSifIsAliveIop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 1);
    }

    void sceSifLoadElf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::sceSifLoadElf(rdram, ctx, runtime);
    }

    void sceSifLoadElfPart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::sceSifLoadElfPart(rdram, ctx, runtime);
    }

    void sceSifLoadFileReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifLoadIopHeap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifLoadModuleBuffer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::sceSifLoadModuleBuffer(rdram, ctx, runtime);
    }

    void sceSifRebootIop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        PS2IopTransport::reset(runtime);
        setReturnS32(ctx, 1);
    }

    void sceSifRegisterRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifRegisterRpc(rdram, ctx, runtime);
    }

    void sceSifRemoveCmdHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t cid = getRegU32(ctx, 4);
        std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
        g_sifCmdHandlers.erase(cid);
        setReturnS32(ctx, 0);
    }

    void sceSifRemoveRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifRemoveRpc(rdram, ctx, runtime);
    }

    void sceSifRemoveRpcQueue(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifRemoveRpcQueue(rdram, ctx, runtime);
    }

    void sceSifResetIop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        PS2IopTransport::reset(runtime);
        setReturnS32(ctx, 1);
    }

    void sceSifRpcLoop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifSetCmdBuffer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t newBuffer = getRegU32(ctx, 4);
        uint32_t prev = 0u;
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            prev = g_sifCmdBuffer;
            g_sifCmdBuffer = newBuffer;
        }
        setReturnU32(ctx, prev);
    }

    void isceSifSetDChain(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        sceSifSetDChain(rdram, ctx, runtime);
    }

    void isceSifSetDma(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        sceSifSetDma(rdram, ctx, runtime);
    }

    namespace
    {
        // Raw-DMA RPC bridge. The retail loader hand-builds SIF RPC packets and
        // kicks them with sceSifSetDma instead of sceSifCallRpc, so no packet
        // ever reaches an HLE service on its own. Decode it here and answer it
        // in place: fill the client struct and signal its completion semaphore,
        // which is exactly what the IOP's reply packet would have caused.
        constexpr uint32_t kSifCidRpcBind = 0x80000009u;
        constexpr uint32_t kSifCidRpcCall = 0x8000000Au;

        // SIF_CMD_INIT_CMD (sifcmd-common.h). The IOP answers it by publishing        // SREG 0 (SIF_SREG_RPCINIT), which is the flag the EE's sceSifInitRpc
        // polls before it will bind anything. Without it the loader spins.
        constexpr uint32_t kSifCidInitCmd = 0x80000002u;
        // SIFCMD reboot request (ps2tek: "80000003h Reboot IOP"); the payload
        // carries "rom0:UDNL <image paths> [-v]".
        constexpr uint32_t kSifCidResetCmd = 0x80000003u;
        // iomanX (sid 0x80000001) builds its request with a semaphore in the
        // first word: FUN_0018a328 does CreateSema, stores the id at packet[0],
        // calls sceSifCallRpc and then WaitSema. The module signals it when the
        // command completes, so the bridge has to, or the caller blocks forever.
        constexpr uint32_t kSidIomanX = 0x80000001u;
        constexpr uint32_t kIomanXPacketSema = 0x00u;
        // The guest's libsif software-register array: sceSifGetSreg(i) is
        // [0x90BA40 + i*4] in this build (see FUN_00187db8).
        constexpr uint32_t kGuestSregBase = 0x0090BA40u;

        // SifRpcClientData_t field offsets, from common/include/sifrpc-common.h.
        constexpr uint32_t kClientSemaId = 0x08u;
        constexpr uint32_t kClientBuf = 0x14u;
        constexpr uint32_t kClientCbuf = 0x18u;
        constexpr uint32_t kClientEndFunction = 0x1Cu;
        constexpr uint32_t kClientEndParam = 0x20u;
        constexpr uint32_t kClientServer = 0x24u;

        // SifRpcBindPkt_t / SifRpcCallPkt_t tail offsets (after the 16-byte
        // SifCmdHeader plus rec_id, pkt_addr and rpc_id).
        constexpr uint32_t kPacketAddrField = 20u;
        constexpr uint32_t kPacketClient = 28u;
        constexpr uint32_t kPacketBindSid = 32u;
        constexpr uint32_t kPacketRpcNumber = 32u;
        constexpr uint32_t kPacketSendSize = 36u;
        constexpr uint32_t kPacketReceiveBuffer = 40u;
        constexpr uint32_t kPacketReceiveSize = 44u;
        constexpr uint32_t kPacketRpcMode = 48u;
        constexpr uint32_t kPacketServerData = 52u;

        // IOP RAM is 2 MiB and the emulated modules live at the bottom, so the
        // last 64 KiB is a safe window for the payload buffers handed to
        // clients as SifRpcServerData_t::buf.
        constexpr uint32_t kRawServerBufferBase = 0x001F0000u;
        constexpr uint32_t kRawServerBufferStride = 0x1000u;
        constexpr uint32_t kRawServerBufferSlots = 16u;
        constexpr uint32_t kRawServerDataSize = 0x40u;

        struct RawSifClient
        {
            uint32_t sid = 0u;
            uint32_t buffer = 0u;
        };

        std::mutex g_rawSifMutex;
        std::unordered_map<uint32_t, RawSifClient> g_rawSifClients;
        uint32_t g_rawSifServerData = 0u;
        uint32_t g_rawSifBufferSlot = 0u;

        bool rawSifBridgeEnabled()
        {
            static const bool enabled = std::getenv("PS2X_SIF_RPC_BRIDGE") == nullptr;
            return enabled;
        }

        bool rawSifTraceEnabled()
        {
            static const bool trace = std::getenv("PS2X_TRACE_SIF") != nullptr;
            return trace;
        }

        // The EE client waits on this semaphore until the reply packet arrives.
        // Nothing else signals it, so a missing signal parks the loader forever.
        void signalRawSifClient(uint8_t *rdram, PS2Runtime *runtime, uint32_t clientAddress)
        {
            if (!runtime || clientAddress == 0u)
            {
                return;
            }
            // SceStdio reads its RPC status word from the *static* reply buffer
            // at 0x90df80 (uncached as 0x2090df80); the fd lseek(SEEK_END)
            // probe showed it stale ("3000" from ROMVER). Mirror the reply
            // there so FUN_0018A328/lseek/read see completion.
            if (std::getenv("PS2X_ZAR_TRACE") != nullptr)
            {
                std::fprintf(stderr,
                             "[sifclient] signal clientAddress=0x%08x\n",
                             clientAddress);
            }
            if (clientAddress == 0x90EA40u)
            {
                // SceStdio polls the static slot 0x90df80 (uncached as
                // 0x2090df80) for the RPC result, but our raw-bridge reply
                // already lands there through the packet's receive buffer.
                // Nothing to mirror: writing again here clobbered a good fd
                // with stale data (the "0xffffffff" the probes showed).
            }
            const uint32_t semaphore = FAST_READ32(clientAddress + kClientSemaId);
            if (semaphore == 0u || semaphore == 0xFFFFFFFFu)
            {
                return;
            }
            (void)runtime->eeScheduler().signalSemaphore(static_cast<int>(semaphore), true);
        }

        void handleRawSifBind(uint8_t *rdram,
                              R5900Context *ctx,
                              PS2Runtime *runtime,
                              uint32_t clientAddress,
                              uint32_t sid)
        {
            if (!runtime || clientAddress == 0u)
            {
                return;
            }
            if (!PS2IopTransport::canBindRpc(runtime, sid))
            {
                // Leave cd->server null so the caller sees the bind fail, which
                // is what an IOP without that service would report.
                if (rawSifTraceEnabled())
                {
                    std::cerr << "[sif:bind] sid=0x" << std::hex << sid << " cd=0x" << clientAddress
                              << " -> unbound" << std::dec << std::endl;
                }
                return;
            }

            uint32_t serverData = 0u;
            uint32_t buffer = 0u;
            {
                std::lock_guard<std::mutex> lock(g_rawSifMutex);
                if (g_rawSifServerData == 0u)
                {
                    g_rawSifServerData = runtime->guestMalloc(kRawServerDataSize, 16u);
                    uint8_t *const block = getMemPtr(rdram, g_rawSifServerData);
                    if (block)
                    {
                        std::memset(block, 0, kRawServerDataSize);
                    }
                }
                serverData = g_rawSifServerData;
                buffer = kRawServerBufferBase +
                         (g_rawSifBufferSlot % kRawServerBufferSlots) * kRawServerBufferStride;
                ++g_rawSifBufferSlot;
                g_rawSifClients[clientAddress] = RawSifClient{sid, buffer};
            }

            WRITE32(clientAddress + kClientBuf, buffer);
            WRITE32(clientAddress + kClientCbuf, buffer);
            WRITE32(clientAddress + kClientServer, serverData);
            signalRawSifClient(rdram, runtime, clientAddress);

            if (rawSifTraceEnabled())
            {
                std::cerr << "[sif:bind] sid=0x" << std::hex << sid << " cd=0x" << clientAddress
                          << " buf=0x" << buffer << " sd=0x" << serverData << std::dec
                          << std::endl;
            }
        }

        // rpc_packet_free (FUN_001887d0): the pool is a fixed array of packet
        // slots and "free" just marks the slot reusable. Without this the pool
        // drains and every later bind/call fails, which shows up as the loader
        // retrying its hand-off loop forever.
        void releaseSifPacket(uint8_t *rdram,
                              R5900Context *ctx,
                              PS2Runtime *runtime,
                              uint32_t packetAddress)
        {
            const uint32_t slot = READ32(packetAddress + kPacketAddrField);
            if (slot == 0u)
            {
                return;
            }
            WRITE32(slot + 0x10u, READ32(slot + 0x10u) & ~1u);
            WRITE32(slot + 0x18u, 0u);
        }

        void handleRawSifCall(uint8_t *rdram,
                              R5900Context *ctx,
                              PS2Runtime *runtime,
                              uint32_t clientAddress,
                              uint32_t packetAddress,
                              uint32_t payloadSource)
        {
            if (!runtime || clientAddress == 0u || packetAddress == 0u)
            {
                return;
            }

            RawSifClient client{};
            {
                std::lock_guard<std::mutex> lock(g_rawSifMutex);
                const auto entry = g_rawSifClients.find(clientAddress);
                if (entry != g_rawSifClients.end())
                {
                    client = entry->second;
                }
            }

            ps2x::iop::RpcRequest request{};
            request.clientAddress = clientAddress;
            request.serverAddress = READ32(packetAddress + kPacketServerData);
            request.serverBuffer = client.buffer;
            request.sid = client.sid;
            request.function = READ32(packetAddress + kPacketRpcNumber);
            request.mode = READ32(packetAddress + kPacketRpcMode);
            request.send = {payloadSource, READ32(packetAddress + kPacketSendSize)};
            request.receive = {READ32(packetAddress + kPacketReceiveBuffer),
                               READ32(packetAddress + kPacketReceiveSize)};

            const ps2x::iop::RpcResult result =
                PS2IopTransport::handleRpc(runtime, rdram, ctx, request);

            if (rawSifTraceEnabled())
            {
                std::cerr << "[sif:call] sid=0x" << std::hex << client.sid
                          << " fn=" << std::dec << request.function
                          << " send=0x" << std::hex << request.send.address << "/0x" << request.send.size
                          << " recv=0x" << request.receive.address << "/0x" << request.receive.size
                          << " handled=" << std::dec << (result.handled ? 1 : 0)
                          << std::endl;
            }

            // Release the RPC packet/client busy bit and signal completion
            // semaphores BEFORE invoking endFunction via EeScheduler::invokeCurrent
            // (which is [[noreturn]] and unwinds the C++ stack).
            releaseSifPacket(rdram, ctx, runtime, packetAddress);

            // iomanX's caller is waiting on its own semaphore, not on the
            // client's: the module signals it once the command has completed.
            if (client.sid == kSidIomanX && request.send.address != 0u)
            {
                const uint32_t semaphore =
                    FAST_READ32(request.send.address + kIomanXPacketSema);
                std::cerr << "[sif:call] iomanX sema=0x" << std::hex << semaphore
                          << std::dec << std::endl;
                if (semaphore != 0u && semaphore != 0xFFFFFFFFu)
                {
                    (void)runtime->eeScheduler().signalSemaphore(static_cast<int>(semaphore),
                                                                 true);
                }
            }

            signalRawSifClient(rdram, runtime, clientAddress);

            // rmode != 0 means the client registered an end function, which on
            // real hardware runs from the SIF interrupt handler when the reply
            // packet lands.
            if (request.mode != 0u)
            {
                const uint32_t endFunction = READ32(clientAddress + kClientEndFunction);
                const uint32_t endParameter = READ32(clientAddress + kClientEndParam);
                if (endFunction != 0u && runtime->hasFunction(endFunction))
                {
                    GuestInvocation callback{};
                    callback.kind = GuestInvocationKind::RpcCallback;
                    callback.context = *ctx;
                    callback.context.pc = endFunction;
                    SET_GPR_U32(&callback.context, 4, endParameter);
                    SET_GPR_U32(&callback.context, 29, runtime->eeScheduler().invocationStackTop());
                    SET_GPR_U32(&callback.context, 31, 0u);
                    runtime->eeScheduler().invokeCurrent(std::move(callback));
                }
            }
        }

        void bridgeRawSifDma(uint8_t *rdram,
                             R5900Context *ctx,
                             PS2Runtime *runtime,
                             const Ps2SifDmaTransfer *transfers,
                             uint32_t count)
        {
            if (!rawSifBridgeEnabled() || !runtime || !transfers || count == 0u)
            {
                return;
            }

            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t packetAddress = transfers[i].src;
                const uint32_t packetSize = static_cast<uint32_t>(transfers[i].size);
                if (packetAddress == 0u || packetSize < 16u)
                {
                    continue;
                }

                // SifCmdHeader_t::psize is the whole packet size in bytes, so a
                // mismatch means this transfer is payload, not a command.
                const uint32_t sizeWord = READ32(packetAddress);
                if ((sizeWord & 0xFFu) != packetSize)
                {
                    continue;
                }

                const uint32_t cid = READ32(packetAddress + 8u);
                if (cid == kSifCidResetCmd)
                {
                    // The retail SifIopReset("rom0:UDNL <images>") reboot
                    // request. On hardware the IOP reboots from the image; we
                    // mark its kernel modules loaded instead (see
                    // notes/ps2recomp-iop-reboot-udnl). The command string
                    // starts at word 6 of the SifCmdHeader_t packet.
                    const uint32_t stringLimit = packetSize - 0x18u;
                    const uint8_t *raw = getConstMemPtr(rdram, packetAddress + 0x18u);
                    std::string command;
                    if (raw != nullptr)
                    {
                        for (uint32_t i = 0u; i < stringLimit && raw[i] != 0u; ++i)
                        {
                            command.push_back(static_cast<char>(raw[i]));
                        }
                    }
                    if (rawSifTraceEnabled())
                    {
                        std::cerr << "[sif:reboot] cid=0x" << std::hex << cid
                                  << std::dec << " cmd='" << command << "'" << std::endl;
                    }
                    if (runtime)
                    {
                        (void)runtime->resetIopKernelFromUdnl(command);
                    }
                    continue;
                }
                if (cid == kSifCidInitCmd)
                {
                    // Stand in for the IOP's reply: RPC init is complete.
                    WRITE32(kGuestSregBase, 1u);
                    if (rawSifTraceEnabled())
                    {
                        std::cerr << "[sif:initcmd] sreg0=1" << std::endl;
                    }
                    continue;
                }
                if (cid != kSifCidRpcBind && cid != kSifCidRpcCall)
                {
                    continue;
                }

                // The payload rides in a sibling descriptor of the same DMA.
                uint32_t payloadSource = 0u;
                for (uint32_t j = 0; j < count; ++j)
                {
                    if (j != i && transfers[j].size > 0)
                    {
                        payloadSource = transfers[j].src;
                        break;
                    }
                }

                if (cid == kSifCidRpcBind)
                {
                    handleRawSifBind(rdram, ctx, runtime, READ32(packetAddress + kPacketClient),
                                     READ32(packetAddress + kPacketBindSid));
                }
                else
                {
                    handleRawSifCall(rdram, ctx, runtime, READ32(packetAddress + kPacketClient),
                                     packetAddress, payloadSource);
                }
                releaseSifPacket(rdram, ctx, runtime, packetAddress);
            }
        }
    }

    void sceSifSetDChain(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;
        setReturnS32(ctx, 0);
    }

    void sceSifSetDma(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t dmatAddr = getRegU32(ctx, 4);
        const uint32_t count = getRegU32(ctx, 5);

        const uint32_t listAddr = getRegU32(ctx, 4);
        PS2_IF_AGRESSIVE_LOGS({
            std::cerr << "[sceSifSetDma:CALL] pc=0x" << std::hex << ctx->pc
                      << " ra=0x" << getRegU32(ctx, 31)
                      << " list=0x" << listAddr
                      << " count=" << std::dec << count
                      << std::endl;

            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t desc = listAddr + i * 16;
                const uint32_t src = READ32(desc + 0);
                const uint32_t dst = READ32(desc + 4);
                const uint32_t size = READ32(desc + 8);
                const uint32_t attr = READ32(desc + 12);

                std::cerr << "[sceSifSetDma:DESC] i=" << i
                          << " src=0x" << std::hex << src
                          << " dst=0x" << dst
                          << " size=0x" << size
                          << " attr=0x" << attr
                          << " pc=0x" << ctx->pc
                          << " ra=0x" << getRegU32(ctx, 31)
                          << std::dec << std::endl;

                static const bool traceSif = std::getenv("PS2X_TRACE_SIF") != nullptr;
                if (traceSif && src != 0u && size >= 16u)
                {
                    const uint32_t words = std::min<uint32_t>(size, 64u) / 4u;
                    std::cerr << "[sceSifSetDma:PKT]";
                    for (uint32_t w = 0; w < words; ++w)
                    {
                        std::cerr << " 0x" << std::hex << READ32(src + w * 4u);
                    }
                    std::cerr << std::dec << std::endl;
                }
            }
        });

        if (!dmatAddr || count == 0u || count > 32u)
        {
            setReturnS32(ctx, 0);
            return;
        }

        std::array<Ps2SifDmaTransfer, 32u> pending{};
        uint32_t pendingCount = 0u;
        bool ok = true;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t entryAddr = dmatAddr + (i * static_cast<uint32_t>(sizeof(Ps2SifDmaTransfer)));
            const uint8_t *entry = getConstMemPtr(rdram, entryAddr);
            if (!entry)
            {
                ok = false;
                break;
            }

            Ps2SifDmaTransfer xfer{};
            std::memcpy(&xfer, entry, sizeof(xfer));
            if (xfer.size <= 0)
            {
                continue;
            }

            const uint32_t sizeBytes = static_cast<uint32_t>(xfer.size);
            if (sizeBytes > PS2_RAM_SIZE)
            {
                ok = false;
                break;
            }
            if (!runtime || !canAccessEeRange(rdram, xfer.src, sizeBytes) || !runtime->isIopMemoryRange(xfer.dest, sizeBytes))
            {
                ok = false;
                break;
            }

            pending[pendingCount++] = xfer;
        }

        if (ok)
        {
            for (uint32_t i = 0; i < pendingCount; ++i)
            {
                const Ps2SifDmaTransfer &xfer = pending[i];
                if (runtime)
                {
                    PS2IopTransport::notifyTransfer(runtime, rdram, {
                                                                        ps2x::iop::SifTransferKind::SetDma,
                                                                        ps2x::iop::SifTransferPhase::BeforeCopy,
                                                                        xfer.src,
                                                                        xfer.dest,
                                                                        static_cast<uint32_t>(xfer.size),
                                                                    });
                }
                const uint32_t sizeBytes = static_cast<uint32_t>(xfer.size);
                std::vector<uint8_t> payload(sizeBytes);
                if (!readEeRange(rdram, xfer.src, payload.data(), sizeBytes) || !runtime->writeIopMemory(xfer.dest, payload.data(), payload.size()))
                {
                    ok = false;
                    break;
                }
                if (runtime)
                {
                    PS2IopTransport::notifyTransfer(runtime, rdram, {
                                                                        ps2x::iop::SifTransferKind::SetDma,
                                                                        ps2x::iop::SifTransferPhase::AfterCopy,
                                                                        xfer.src,
                                                                        xfer.dest,
                                                                        static_cast<uint32_t>(xfer.size),
                                                                    });
                }
            }
        }

        if (!ok)
        {
            static uint32_t warnCount = 0;
            if (warnCount < 32u)
            {
                PS2_IF_AGRESSIVE_LOGS({
                    std::cerr << "sceSifSetDma failed dmat=0x" << std::hex << dmatAddr
                              << " count=0x" << count
                              << std::dec << std::endl;
                });
                ++warnCount;
            }
            setReturnS32(ctx, 0);
            return;
        }

        // Set the return DMA ID and update SIF1 DMAC state BEFORE bridging raw
        // SIF calls, because handleRawSifCall invokes the client's endFunction
        // via EeScheduler::invokeCurrent (which is [[noreturn]] and snapshots *ctx).
        const uint32_t dmaId = allocateSifDmaTransferId();
        setReturnS32(ctx, static_cast<int32_t>(dmaId));

        // Model the SIF1 (EE->IOP) DMAC channel completion. Our SIF transport is
        // emulated above this level, so the channel registers never moved and
        // guest code polling them (the loading state waits for SIF1 MADR to
        // advance past the VIF1 TADR window) would spin forever.
        {
            PS2Memory &mem = runtime->memory();
            uint32_t lastEnd = 0u;
            for (uint32_t i = 0u; i < pendingCount; ++i)
            {
                if (pending[i].size <= 0)
                    continue;
                lastEnd = (pending[i].src + static_cast<uint32_t>(pending[i].size)) & 0x7FFFFFF0u;
            }
            if (lastEnd != 0u)
            {
                mem.writeIORegister(0x1000C410u, lastEnd);
                mem.writeIORegister(0x1000C420u, 0u);
                const uint32_t chcr = mem.readIORegister(0x1000C400u);
                mem.writeIORegister(0x1000C400u, chcr & ~0x100u);
            }
        }

        bridgeRawSifDma(rdram, ctx, runtime, pending.data(), pendingCount);

        ps2_syscalls::dispatchDmacHandlersForCause(rdram, runtime, 5u);
    }

    void sceSifSetIopAddr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnU32(ctx, getRegU32(ctx, 5));
    }

    void sceSifSetReg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t reg = getRegU32(ctx, 4);
        const uint32_t value = getRegU32(ctx, 5);
        uint32_t prev = 0u;
        bool shouldLog = false;
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            auto it = g_sifRegs.find(reg);
            if (it != g_sifRegs.end())
            {
                prev = it->second;
            }
            g_sifRegs[reg] = value;
            shouldLog = shouldTraceSifReg(reg) && g_sifSetRegLogCount < 128u;
            if (shouldLog)
            {
                ++g_sifSetRegLogCount;
            }
        }
        if (shouldLog)
        {
            PS2_IF_AGRESSIVE_LOGS({
                auto flags = std::cerr.flags();
                std::cerr << "[sceSifSetReg] reg=0x" << std::hex << reg
                          << " prev=0x" << prev
                          << " value=0x" << value
                          << " pc=0x" << (ctx ? ctx->pc : 0u)
                          << " ra=0x" << (ctx ? getRegU32(ctx, 31) : 0u)
                          << std::dec << std::endl;
                std::cerr.flags(flags);
            });
        }
        setReturnU32(ctx, prev);
    }

    void sceSifSetRpcQueue(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::SifSetRpcQueue(rdram, ctx, runtime);
    }

    void sceSifSetSreg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t reg = getRegU32(ctx, 4);
        const uint32_t value = getRegU32(ctx, 5);
        uint32_t prev = 0u;
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            auto it = g_sifSregs.find(reg);
            if (it != g_sifSregs.end())
            {
                prev = it->second;
            }
            g_sifSregs[reg] = value;
        }
        setReturnU32(ctx, prev);
    }

    void sceSifSetSysCmdBuffer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t newBuffer = getRegU32(ctx, 4);
        uint32_t prev = 0u;
        {
            std::lock_guard<std::mutex> lock(g_sifCmdStateMutex);
            prev = g_sifSysCmdBuffer;
            g_sifSysCmdBuffer = newBuffer;
        }
        setReturnU32(ctx, prev);
    }

    void sceSifStopDma(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSifSyncIop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 1);
    }

    void sceSifWriteBackDCache(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    bool serializeSifState(std::ostream &out)
    {
        auto writePod = [&out](const auto &v) -> bool
        {
            out.write(reinterpret_cast<const char *>(&v), sizeof(v));
            return out.good();
        };

        std::lock_guard<std::mutex> dmaLock(g_sifDmaTransferMutex);
        std::lock_guard<std::mutex> cmdLock(g_sifCmdStateMutex);

        if (!writePod(g_nextSifDmaTransferId) ||
            !writePod(g_sifCmdBuffer) ||
            !writePod(g_sifSysCmdBuffer) ||
            !writePod(g_sifCmdInitialized))
        {
            return false;
        }

        const uint32_t regCount = static_cast<uint32_t>(g_sifRegs.size());
        if (!writePod(regCount))
            return false;
        for (const auto &[k, v] : g_sifRegs)
        {
            if (!writePod(k) || !writePod(v))
                return false;
        }

        const uint32_t sregCount = static_cast<uint32_t>(g_sifSregs.size());
        if (!writePod(sregCount))
            return false;
        for (const auto &[k, v] : g_sifSregs)
        {
            if (!writePod(k) || !writePod(v))
                return false;
        }

        const uint32_t handlerCount = static_cast<uint32_t>(g_sifCmdHandlers.size());
        if (!writePod(handlerCount))
            return false;
        for (const auto &[k, h] : g_sifCmdHandlers)
        {
            if (!writePod(k) || !writePod(h.function) || !writePod(h.argument))
                return false;
        }
        return out.good();
    }

    bool deserializeSifState(std::istream &in)
    {
        auto readPod = [&in](auto &v) -> bool
        {
            in.read(reinterpret_cast<char *>(&v), sizeof(v));
            return in.good();
        };

        std::lock_guard<std::mutex> dmaLock(g_sifDmaTransferMutex);
        std::lock_guard<std::mutex> cmdLock(g_sifCmdStateMutex);

        if (!readPod(g_nextSifDmaTransferId) ||
            !readPod(g_sifCmdBuffer) ||
            !readPod(g_sifSysCmdBuffer) ||
            !readPod(g_sifCmdInitialized))
        {
            return false;
        }

        uint32_t regCount = 0u;
        if (!readPod(regCount))
            return false;
        g_sifRegs.clear();
        for (uint32_t i = 0u; i < regCount; ++i)
        {
            uint32_t k = 0u, v = 0u;
            if (!readPod(k) || !readPod(v))
                return false;
            g_sifRegs[k] = v;
        }

        uint32_t sregCount = 0u;
        if (!readPod(sregCount))
            return false;
        g_sifSregs.clear();
        for (uint32_t i = 0u; i < sregCount; ++i)
        {
            uint32_t k = 0u, v = 0u;
            if (!readPod(k) || !readPod(v))
                return false;
            g_sifSregs[k] = v;
        }

        uint32_t handlerCount = 0u;
        if (!readPod(handlerCount))
            return false;
        g_sifCmdHandlers.clear();
        for (uint32_t i = 0u; i < handlerCount; ++i)
        {
            uint32_t k = 0u, fn = 0u, arg = 0u;
            if (!readPod(k) || !readPod(fn) || !readPod(arg))
                return false;
            g_sifCmdHandlers[k] = SifCmdHandler{fn, arg};
        }
        return in.good();
    }
}
