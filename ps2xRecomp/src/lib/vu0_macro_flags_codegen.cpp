#include "ps2recomp/vu0_macro_flags_codegen.h"
#include "ps2recomp/instructions.h"
#include "ps2recomp/types.h"

#include <algorithm>
#include <fmt/format.h>
#include <stdexcept>

namespace ps2recomp
{
    namespace
    {
        // ADD/SUB/MADD/MSUB/MUL (inclui OPM*) nas duas tabelas macro; ficam de
        // fora MAX, MINI, ABS, CLIP, ITOF, FTOI e as inteiras.
        bool isSpecial1Fmac(uint32_t func)
        {
            const bool maxOrMini = (func >= 0x10u && func <= 0x17u) || func == 0x1Du ||
                                   func == 0x1Fu || func == 0x2Bu;
            return func <= 0x2Eu && !maxOrMini;
        }

        bool isSpecial2Fmac(uint32_t index)
        {
            return index <= 0x0Fu || (index >= 0x18u && index <= 0x1Cu) || index == 0x1Eu ||
                   (index >= 0x20u && index <= 0x2Au) || (index >= 0x2Cu && index <= 0x2Eu);
        }
    }

    bool readsVu0MacFlags(const std::vector<Instruction> &instructions)
    {
        return std::any_of(instructions.begin(), instructions.end(), [](const Instruction &inst)
        {
            return inst.opcode == OPCODE_COP2 && inst.rs == COP2_CFC2 &&
                   (inst.rd == VU0_CR_STATUS || inst.rd == VU0_CR_MAC);
        });
    }

    std::string vu0MacFlagUpdate(const Instruction &inst)
    {
        if (inst.opcode != OPCODE_COP2 || inst.rs < COP2_CO)
            return {};
        const uint32_t func = inst.raw & 0x3Fu;
        const bool special2 = func >= 0x3Cu;
        const uint32_t index = special2 ? ((((inst.raw >> 6) & 0x1Fu) << 2) | (inst.raw & 0x3u)) : func;
        if (special2 ? !isSpecial2Fmac(index) : !isSpecial1Fmac(index))
            return {};

        const uint32_t fd = (inst.raw >> 6) & 0x1Fu;
        if (!special2 && fd == 0u)
            throw std::runtime_error(fmt::format(
                "FMAC macro com destino vf0 em função que lê flags: raw=0x{:08X}, "
                "esperado destino vf1..vf31 ou ACC", inst.raw));
        const std::string result = special2 ? std::string("ctx->vu0_acc")
                                            : fmt::format("ctx->vu0_vf[{}]", fd);
        return fmt::format("ps2Vu0RecordMacFlags(ctx->vu0_status, ctx->vu0_mac_flags, {}, 0x{:X});",
                           result, (inst.raw >> 21) & 0xFu);
    }
}
