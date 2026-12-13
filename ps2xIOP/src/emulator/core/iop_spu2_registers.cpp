#include "iop_spu2.h"

// Register side of IopSpu2: what the IOP reads and writes at 0x1F900000.
namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kAddressMask = IopSpu2::kRamWords - 1u;
        constexpr uint32_t kCoreBytes = 0x400u;
        constexpr uint32_t kSharedBase = 0x760u;
        constexpr uint32_t kVoiceAddressEnd = spu2reg::kVoiceAddresses + IopSpu2::kVoicesPerCore * 12u;
        constexpr uint32_t kVoiceParamsEnd = IopSpu2::kVoicesPerCore * 16u;
        constexpr uint32_t kEnvelopeLevel = 0xAu;
    }

    // Address registers hold bits 19..16 in the first word, 15..0 in the second.
    uint32_t IopSpu2::address20(uint32_t offset) const
    {
        return ((static_cast<uint32_t>(reg(offset)) << 16u) | reg(offset + 2u)) & kAddressMask;
    }

    void IopSpu2::setAddress20(uint32_t offset, uint32_t address)
    {
        reg(offset) = static_cast<uint16_t>((address & kAddressMask) >> 16u);
        reg(offset + 2u) = static_cast<uint16_t>(address);
    }

    uint16_t IopSpu2::readVoiceAddress(uint32_t core, uint32_t offset) const
    {
        const uint32_t index = (offset - spu2reg::kVoiceAddresses) / 12u;
        const uint32_t field = (offset - spu2reg::kVoiceAddresses) % 12u;
        const Voice &voice = m_voices[core][index];
        uint32_t address = 0u;
        if (field < 4u)
            return reg(core * kCoreBytes + offset);
        if (field < 8u)
            address = voice.loopAddress;
        else // NAX: one header word, then four samples a word
            address = (voice.blockAddress + 1u + voice.sampleIndex / 4u) & kAddressMask;
        return static_cast<uint16_t>((field & 2u) != 0u ? address : address >> 16u);
    }

    uint16_t IopSpu2::read16(uint32_t offset) const
    {
        offset &= ~1u;
        if (offset >= kRegisterBytes)
            return 0u;
        if (offset >= kSharedBase)
            return reg(offset);
        const uint32_t core = offset / kCoreBytes;
        const uint32_t local = offset % kCoreBytes;
        if (local < kVoiceParamsEnd && (local & 0xFu) == kEnvelopeLevel)
            return static_cast<uint16_t>(m_voices[core][local >> 4u].envelope.level());
        if (local >= spu2reg::kVoiceAddresses && local < kVoiceAddressEnd)
            return readVoiceAddress(core, local);
        if (local == spu2reg::kEndFlags)
            return static_cast<uint16_t>(m_endFlags[core]);
        if (local == spu2reg::kEndFlags + 2u)
            return static_cast<uint16_t>(m_endFlags[core] >> 16u);
        return reg(offset);
    }

    void IopSpu2::writeVoiceAddress(uint32_t core, uint32_t offset, uint16_t value)
    {
        const uint32_t index = (offset - spu2reg::kVoiceAddresses) / 12u;
        const uint32_t field = (offset - spu2reg::kVoiceAddresses) % 12u;
        reg(core * kCoreBytes + offset) = value;
        if (field < 4u)
            return; // SSA is read at key on
        const uint32_t pair = core * kCoreBytes + offset - (field & 2u);
        if (field < 8u)
            m_voices[core][index].loopAddress = address20(pair);
        else
            m_voices[core][index].blockAddress = address20(pair);
    }

    void IopSpu2::writeCoreRegister(uint32_t core, uint32_t offset, uint16_t value)
    {
        const uint32_t base = core * kCoreBytes;
        switch (offset)
        {
        case spu2reg::kKeyOn:
            keyOn(core, value);
            break;
        case spu2reg::kKeyOn + 2u:
            keyOn(core, static_cast<uint32_t>(value) << 16u);
            break;
        case spu2reg::kKeyOff:
            keyOff(core, value);
            break;
        case spu2reg::kKeyOff + 2u:
            keyOff(core, static_cast<uint32_t>(value) << 16u);
            break;
        case spu2reg::kAttributes:
            if ((value & spu2reg::kAttributeIrqEnable) == 0u)
                reg(spu2reg::kIrqInfo) &= static_cast<uint16_t>(~(4u << core));
            break;
        case spu2reg::kTransferData:
        {
            const uint32_t target = address20(base + spu2reg::kTransferAddress);
            checkIrqAddress(target, 1u);
            m_ram[target] = value;
            setAddress20(base + spu2reg::kTransferAddress, target + 1u);
            return;
        }
        case spu2reg::kAutoDmaControl:
            if ((value & (1u << core)) == 0u)
                m_streams[core].reading = false;
            break;
        case spu2reg::kEndFlags:
        case spu2reg::kEndFlags + 2u:
            m_endFlags[core] = 0u;
            return;
        default:
            break;
        }
        reg(base + offset) = value;
    }

    void IopSpu2::write16(uint32_t offset, uint16_t value)
    {
        offset &= ~1u;
        if (offset >= kRegisterBytes)
            return;
        if (offset >= kSharedBase)
        {
            reg(offset) = value;
            return;
        }
        const uint32_t core = offset / kCoreBytes;
        const uint32_t local = offset % kCoreBytes;
        if (local >= spu2reg::kVoiceAddresses && local < kVoiceAddressEnd)
            writeVoiceAddress(core, local, value);
        else
            writeCoreRegister(core, local, value);
    }
}
