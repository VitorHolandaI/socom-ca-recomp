#include "ps2_spu2_test_support.h"
#include "emulator/core/iop_memory.h"

#include <cstring>
#include <vector>

using namespace ps2x::iop::detail;

namespace
{
    constexpr uint32_t kSpu2 = 0x1F900000u;
    constexpr uint32_t kDma0Madr = 0x1F8010C0u;
    constexpr uint32_t kDma1Madr = 0x1F801500u;

    // MADR, BCR (16 words a block) and CHCR with the start bit, as libsd does.
    void startDma(IopMemory &memory, uint32_t madrRegister, uint32_t address, uint32_t blocks)
    {
        memory.write32(madrRegister, address);
        memory.write32(madrRegister + 4u, (blocks << 16u) | 0x10u);
        memory.write32(madrRegister + 8u, 0x01000201u);
    }
}

void spu2test::memoryTests(TestCase &tc)
{
    tc.Run("memory: 16-bit SPU2 registers reach the chip once each", [](TestCase &t)
    {
        IopMemory memory;
        memory.write16(kSpu2 + spu2reg::kTransferAddress, 0x0001u);
        memory.write16(kSpu2 + spu2reg::kTransferAddress + 2u, 0x2000u);
        memory.write16(kSpu2 + spu2reg::kTransferData, 0xCAFEu);
        t.Equals(static_cast<uint32_t>(memory.spu2().ram()[0x12000u]), 0xCAFEu, "one data port write, one word");
        t.Equals(static_cast<uint32_t>(memory.read16(kSpu2 + spu2reg::kTransferAddress + 2u)), 0x2001u, "address moved by one");
        t.Equals(memory.read32(kSpu2 + spu2reg::kTransferAddress), 0x20010001u, "32-bit read joins two registers");
        t.Equals(static_cast<uint32_t>(memory.read8(kSpu2 + spu2reg::kTransferAddress + 3u)), 0x20u, "byte read");

        memory.write16(kSpu2 + 0x400u + spu2reg::kMixerEnable, 0x0FFCu);
        memory.write8(kSpu2 + 0x400u + spu2reg::kMixerEnable, 0xF0u);
        t.Equals(static_cast<uint32_t>(memory.read16(kSpu2 + 0x400u + spu2reg::kMixerEnable)), 0x0FF0u, "byte write keeps the other half");
    });

    tc.Run("memory: DMA channel 4 copies IOP RAM into sound RAM and asks for its interrupt", [](TestCase &t)
    {
        IopMemory memory;
        std::vector<uint8_t> bank(128u);
        for (size_t i = 0u; i < bank.size(); ++i)
            bank[i] = static_cast<uint8_t>(i + 1u);
        t.IsTrue(memory.writeRam(0x30000u, bank.data(), bank.size()), "bank in IOP RAM");
        memory.write16(kSpu2 + spu2reg::kTransferAddress, 0x0000u);
        memory.write16(kSpu2 + spu2reg::kTransferAddress + 2u, 0x5000u);
        startDma(memory, kDma0Madr, 0x30000u, 2u);

        t.Equals(std::memcmp(memory.spu2().ram().data() + 0x5000u, bank.data(), bank.size()), 0, "128 bytes copied");
        const auto dma = memory.takeDmaStart();
        t.IsTrue(dma.has_value() && dma->irq == IopMemory::Spu2DmaIrq[0], "interrupt of channel 4 scheduled");
        t.Equals(memory.read32(kDma0Madr + 8u) & 0x01000000u, 0u, "start bit cleared");
        t.Equals(memory.read32(kDma0Madr), 0x30000u + 128u, "MADR at the end of the block");
        t.IsTrue((memory.read16(kSpu2 + spu2reg::kStatus) & spu2reg::kStatusDmaReady) != 0u, "STATX ready");
    });

    tc.Run("memory: with AutoDMA on, channel 7 streams and MADR follows the playback", [](TestCase &t)
    {
        IopMemory memory;
        std::vector<int16_t> pcm(1024u, 500);
        t.IsTrue(memory.writeRam(0x40000u, pcm.data(), pcm.size() * 2u), "PCM in IOP RAM");
        memory.write16(kSpu2 + 0x400u + spu2reg::kAutoDmaControl, 2u);
        startDma(memory, kDma1Madr, 0x40000u, 32u); // 2048 bytes

        t.IsFalse(memory.takeDmaStart().has_value(), "no interrupt at the start of a stream");
        t.Equals(memory.read32(kDma1Madr), 0x40000u, "MADR at the first chunk");
        memory.spu2().advance(1u, nullptr);
        t.Equals(memory.read32(kDma1Madr), 0x40000u + 1024u, "MADR after one chunk was taken");
        memory.spu2().advance(256u, nullptr);
        t.IsTrue(memory.spu2().takeDmaInterrupt(1u), "interrupt when the last chunk is taken");
        memory.reset();
        t.Equals(memory.read32(kDma1Madr), 0u, "reset drops the stream");
    });
}
