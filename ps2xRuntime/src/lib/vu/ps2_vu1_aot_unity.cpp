// Direct C++ basic-block AOT runner for one pinned VU1 microcode blob.
#ifndef PS2X_VU1_AOT_INC
#error "PS2X_VU1_AOT_INC must name the file written by tools/vu1_aot/generate.py"
#endif

#include "ps2_vu1_core.cpp"
#include "ps2_vu1_upper.cpp"
#include "ps2_vu1_lower.cpp"

#include "runtime/ps2_vu1_clip_pass.h"
#include "runtime/ps2_vu1_command_trace.h"
#include "runtime/ps2_vu1_fmac_lanes.h"
#include "runtime/ps2_vu1_native.h"

namespace
{
    inline void aotUpdateFlagsImmediate(VU1State &st, const float *res, uint8_t dest,
                                        bool fastShortcut, uint16_t &statusOut)
    {
        // Fast path: when all written lanes are strictly normal, MAC/status only
        // need sign+zero bits (no long double sticky math).
        uint32_t mac = 0u;
        bool allNormal = fastShortcut;
        for (int c = 0; c < 4; ++c)
        {
            if ((dest & (8 >> c)) == 0)
                continue;
            const uint32_t laneBit = 1u << (3 - c);
            uint32_t bits = 0u;
            std::memcpy(&bits, &res[c], sizeof(bits));
            const uint32_t exp = (bits >> 23) & 0xFFu;
            if (exp == 0u || exp == 0xFFu)
            {
                allNormal = false;
                break;
            }
            if ((bits & 0x80000000u) != 0u)
                mac |= (0x10u << (3 - c));
            (void)laneBit;
        }
        if (allNormal)
        {
            st.mac = mac;
            uint32_t s = st.status & ~0x3Fu;
            if ((mac & 0x000Fu) != 0u) s |= 0x01u;
            if ((mac & 0x00F0u) != 0u) s |= 0x02u;
            if ((mac & 0x0F00u) != 0u) s |= 0x04u;
            if ((mac & 0xF000u) != 0u) s |= 0x08u;
            st.status = s | ((s & 0x0Fu) << 6);
            statusOut = 1u;
            return;
        }
        statusOut = 0u;
    }

    inline uint32_t aotVuDataAddr(int32_t baseVi, int32_t imm11, uint32_t dataSize)
    {
        const int32_t qword = static_cast<int16_t>(baseVi) + imm11;
        return (static_cast<uint32_t>(static_cast<uint16_t>(qword)) * 16u) & (dataSize - 1u);
    }

    inline int32_t aotReadIlwField(const uint8_t *vuData, uint32_t addr, uint8_t dest)
    {
        uint32_t comp = 0u;
        if (dest & 8u) comp = 0u;
        else if (dest & 4u) comp = 1u;
        else if (dest & 2u) comp = 2u;
        else if (dest & 1u) comp = 3u;
        uint32_t word = 0u;
        std::memcpy(&word, vuData + addr + comp * 4u, sizeof(word));
        return static_cast<int16_t>(word & 0xFFFFu);
    }

    inline void aotWriteIswField(uint8_t *vuData, uint32_t addr, uint8_t dest, int32_t val)
    {
        const uint32_t word = static_cast<uint32_t>(static_cast<uint16_t>(val));
        for (int c = 0; c < 4; ++c)
        {
            if (dest & (8 >> c))
                std::memcpy(vuData + addr + static_cast<uint32_t>(c) * 4u, &word, sizeof(word));
        }
    }
} // namespace

#include PS2X_VU1_AOT_INC

#include "runtime/ps2_vu0_direct.h"

#ifdef PS2X_VU0_AOT_INC
#include PS2X_VU0_AOT_INC
#else
bool vu0RunDirect(uint64_t, uint32_t, vu0direct::Regs &)
{
    return false;
}

bool VU1Interpreter::hasCompiledVu0(uint64_t)
{
    return false;
}

VU1Interpreter::StepOutcome VU1Interpreter::runCompiledVu0(uint64_t, const RunContext &)
{
    return StepOutcome::NotCompiled;
}
#endif
