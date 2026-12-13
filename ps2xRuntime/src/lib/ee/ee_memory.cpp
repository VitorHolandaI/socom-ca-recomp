// Load/store instructions for the EE interpreter.
//
// Only the aligned forms are implemented. The runtime-built stubs the
// interpreter exists for use plain `lw`/`ld`/`sw`/`sd`, so the unaligned
// variants (lwl/lwr/swl/swr/ldl/ldr/sdl/sdr) throw instead of guessing: a
// silent wrong merge would corrupt guest state far away from here.

#include "ee_internal.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace ps2_ee_interp::detail
{
    StepResult executeMemory(uint8_t *rdram,
                             R5900Context *ctx,
                             PS2Runtime *runtime,
                             uint32_t pc,
                             uint32_t insn)
    {
        const uint32_t base = GPR_U32(ctx, rsOf(insn));
        const uint32_t rt = rtOf(insn);
        const uint32_t address = base + static_cast<uint32_t>(simmOf(insn));

        switch (opcodeOf(insn))
        {
        case 0x20: // lb
            SET_GPR_S32(ctx, rt, static_cast<int32_t>(static_cast<int8_t>(READ8(address))));
            return fallThrough();
        case 0x24: // lbu
            SET_GPR_S32(ctx, rt, static_cast<int32_t>(READ8(address)));
            return fallThrough();
        case 0x21: // lh
            SET_GPR_S32(ctx, rt, static_cast<int32_t>(static_cast<int16_t>(READ16(address))));
            return fallThrough();
        case 0x25: // lhu
            SET_GPR_S32(ctx, rt, static_cast<int32_t>(READ16(address)));
            return fallThrough();
        case 0x23: // lw
            SET_GPR_S32(ctx, rt, static_cast<int32_t>(READ32(address)));
            return fallThrough();
        case 0x27: // lwu
            SET_GPR_U64(ctx, rt, static_cast<uint64_t>(READ32(address)));
            return fallThrough();
        case 0x37: // ld
            SET_GPR_U64(ctx, rt, READ64(address));
            return fallThrough();
        case 0x1E: // lq
            ctx->r[rt] = _mm_set_epi64x(static_cast<int64_t>(READ64(address + 8u)),
                                        static_cast<int64_t>(READ64(address)));
            return fallThrough();
        case 0x31: // lwc1
        {
            uint32_t bits = READ32(address);
            std::memcpy(&ctx->f[rt], &bits, sizeof(bits));
            return fallThrough();
        }
        case 0x28: // sb
            WRITE8(address, static_cast<uint8_t>(GPR_U32(ctx, rt)));
            return fallThrough();
        case 0x29: // sh
            WRITE16(address, static_cast<uint16_t>(GPR_U32(ctx, rt)));
            return fallThrough();
        case 0x2B: // sw
            WRITE32(address, GPR_U32(ctx, rt));
            return fallThrough();
        case 0x3F: // sd
            WRITE64(address, GPR_U64(ctx, rt));
            return fallThrough();
        case 0x1F: // sq
            WRITE64(address, GPR_U64(ctx, rt));
            WRITE64(address + 8u,
                    static_cast<uint64_t>(_mm_extract_epi64(ctx->r[rt], 1)));
            return fallThrough();
        case 0x39: // swc1
        {
            uint32_t bits = 0u;
            std::memcpy(&bits, &ctx->f[rt], sizeof(bits));
            WRITE32(address, bits);
            return fallThrough();
        }
        default:
            break;
        }
        throw decodeError(pc, insn, "load/store opcode");
    }
}
