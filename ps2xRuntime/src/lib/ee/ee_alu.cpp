// Integer ALU, shift and branch instructions for the EE interpreter.

#include "ee_internal.h"

#include "ps2_runtime_macros.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace ps2_ee_interp::detail
{
    std::runtime_error decodeError(uint32_t pc, uint32_t insn, const char *what)
    {
        char message[160];
        std::snprintf(message,
                      sizeof(message),
                      "EE interpreter: unsupported %s at pc=0x%08x insn=0x%08x",
                      what,
                      pc,
                      insn);
        return std::runtime_error(message);
    }

    namespace
    {
        // MIPS III: a 32-bit result is sign-extended into the 64-bit register.
        int32_t signExtend32(uint32_t value)
        {
            return static_cast<int32_t>(value);
        }

        StepResult executeShift(uint8_t *rdram,
                                R5900Context *ctx,
                                PS2Runtime *runtime,
                                uint32_t pc,
                                uint32_t insn)
        {
            const uint32_t rs = rsOf(insn);
            const uint32_t rt = rtOf(insn);
            const uint32_t rd = rdOf(insn);
            const uint32_t sa = saOf(insn);
            const uint32_t variable = GPR_U32(ctx, rs) & 31u;

            switch (functOf(insn))
            {
            case 0x00: // sll, and the nop encoding
                SET_GPR_S32(ctx, rd, signExtend32(GPR_U32(ctx, rt) << sa));
                return fallThrough();
            case 0x02: // srl
                SET_GPR_S32(ctx, rd, signExtend32(GPR_U32(ctx, rt) >> sa));
                return fallThrough();
            case 0x03: // sra
                SET_GPR_S32(ctx, rd, GPR_S32(ctx, rt) >> sa);
                return fallThrough();
            case 0x04: // sllv
                SET_GPR_S32(ctx, rd, signExtend32(GPR_U32(ctx, rt) << variable));
                return fallThrough();
            case 0x06: // srlv
                SET_GPR_S32(ctx, rd, signExtend32(GPR_U32(ctx, rt) >> variable));
                return fallThrough();
            case 0x07: // srav
                SET_GPR_S32(ctx, rd, GPR_S32(ctx, rt) >> variable);
                return fallThrough();
            case 0x14: // dsllv
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) << variable);
                return fallThrough();
            case 0x16: // dsrlv
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) >> variable);
                return fallThrough();
            case 0x17: // dsrav
                SET_GPR_U64(ctx, rd, static_cast<uint64_t>(GPR_S64(ctx, rt) >> variable));
                return fallThrough();
            case 0x38: // dsll
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) << sa);
                return fallThrough();
            case 0x3A: // dsrl
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) >> sa);
                return fallThrough();
            case 0x3B: // dsra
                SET_GPR_U64(ctx, rd, static_cast<uint64_t>(GPR_S64(ctx, rt) >> sa));
                return fallThrough();
            case 0x3C: // dsll32
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) << (sa + 32u));
                return fallThrough();
            case 0x3E: // dsrl32
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) >> (sa + 32u));
                return fallThrough();
            case 0x3F: // dsra32
                SET_GPR_U64(ctx,
                            rd,
                            static_cast<uint64_t>(GPR_S64(ctx, rt) >> (sa + 32u)));
                return fallThrough();
            default:
                break;
            }
            throw decodeError(pc, insn, "shift funct");
        }

        StepResult executeArithmetic(uint8_t *rdram,
                                     R5900Context *ctx,
                                     PS2Runtime *runtime,
                                     uint32_t pc,
                                     uint32_t insn)
        {
            const uint32_t rs = rsOf(insn);
            const uint32_t rt = rtOf(insn);
            const uint32_t rd = rdOf(insn);

            switch (functOf(insn))
            {
            case 0x20: // add
            case 0x21: // addu
                SET_GPR_S32(ctx, rd, signExtend32(GPR_U32(ctx, rs) + GPR_U32(ctx, rt)));
                return fallThrough();
            case 0x22: // sub
            case 0x23: // subu
                SET_GPR_S32(ctx, rd, signExtend32(GPR_U32(ctx, rs) - GPR_U32(ctx, rt)));
                return fallThrough();
            case 0x24: // and
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) & GPR_U64(ctx, rt));
                return fallThrough();
            case 0x25: // or
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) | GPR_U64(ctx, rt));
                return fallThrough();
            case 0x26: // xor
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) ^ GPR_U64(ctx, rt));
                return fallThrough();
            case 0x27: // nor
                SET_GPR_U64(ctx, rd, ~(GPR_U64(ctx, rs) | GPR_U64(ctx, rt)));
                return fallThrough();
            case 0x2A: // slt
                SET_GPR_S32(ctx, rd, GPR_S64(ctx, rs) < GPR_S64(ctx, rt) ? 1 : 0);
                return fallThrough();
            case 0x2B: // sltu
                SET_GPR_S32(ctx, rd, GPR_U64(ctx, rs) < GPR_U64(ctx, rt) ? 1 : 0);
                return fallThrough();
            case 0x2C: // dadd
            case 0x2D: // daddu
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) + GPR_U64(ctx, rt));
                return fallThrough();
            case 0x2E: // dsub
            case 0x2F: // dsubu
                SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) - GPR_U64(ctx, rt));
                return fallThrough();
            default:
                break;
            }
            throw decodeError(pc, insn, "arithmetic funct");
        }

        StepResult executeMultiply(uint8_t *rdram,
                                   R5900Context *ctx,
                                   PS2Runtime *runtime,
                                   uint32_t pc,
                                   uint32_t insn)
        {
            const uint32_t rs = rsOf(insn);
            const uint32_t rt = rtOf(insn);

            switch (functOf(insn))
            {
            case 0x10: // mfhi
                SET_GPR_U64(ctx, rdOf(insn), ctx->hi);
                return fallThrough();
            case 0x11: // mthi
                ctx->hi = GPR_U64(ctx, rs);
                return fallThrough();
            case 0x12: // mflo
                SET_GPR_U64(ctx, rdOf(insn), ctx->lo);
                return fallThrough();
            case 0x13: // mtlo
                ctx->lo = GPR_U64(ctx, rs);
                return fallThrough();
            case 0x18: // mult: 32-bit operands, 64-bit product split in sign-extended halves
            {
                const int64_t product = static_cast<int64_t>(GPR_S32(ctx, rs)) *
                                        static_cast<int64_t>(GPR_S32(ctx, rt));
                ctx->lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(product)));
                ctx->hi = static_cast<uint64_t>(
                    static_cast<int64_t>(static_cast<int32_t>(product >> 32)));
                // R5900 three-operand form: multip Rd, Rs, Rt also writes Rd = LO.
                if (const uint32_t rd = rdOf(insn); rd != 0u)
                    SET_GPR_U64(ctx, rd, ctx->lo);
                return fallThrough();
            }
            case 0x19: // multu: zero-extended 32-bit operands, halves sign-extended
            {
                // PCSX2 R5900OpcodeImpl.cpp MULTU: "sign-extend into 64 bits even
                // though it's an unsigned mult" — LO/HI are (s32) halves.
                const uint64_t product = static_cast<uint64_t>(GPR_U32(ctx, rs)) *
                                         static_cast<uint64_t>(GPR_U32(ctx, rt));
                ctx->lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(product)));
                ctx->hi = static_cast<uint64_t>(
                    static_cast<int64_t>(static_cast<int32_t>(product >> 32)));
                if (const uint32_t rd = rdOf(insn); rd != 0u)
                    SET_GPR_U64(ctx, rd, ctx->lo);
                return fallThrough();
            }
            case 0x1A: // div
            {
                const int32_t divisor = GPR_S32(ctx, rt);
                if (divisor == 0)
                {
                    ctx->lo = (GPR_S32(ctx, rs) < 0) ? 1u : 0xFFFFFFFFu;
                    ctx->hi = static_cast<uint64_t>(static_cast<int64_t>(GPR_S32(ctx, rs)));
                    return fallThrough();
                }
                ctx->lo = static_cast<uint64_t>(
                    static_cast<int64_t>(GPR_S32(ctx, rs) / divisor));
                ctx->hi = static_cast<uint64_t>(
                    static_cast<int64_t>(GPR_S32(ctx, rs) % divisor));
                return fallThrough();
            }
            case 0x1B: // divu
            {
                const uint32_t divisor = GPR_U32(ctx, rt);
                if (divisor == 0u)
                {
                    ctx->lo = 0xFFFFFFFFu;
                    ctx->hi = GPR_U32(ctx, rs);
                    return fallThrough();
                }
                ctx->lo = GPR_U32(ctx, rs) / divisor;
                ctx->hi = GPR_U32(ctx, rs) % divisor;
                return fallThrough();
            }
            default:
                break;
            }
            throw decodeError(pc, insn, "multiply funct");
        }
    }

    StepResult executeSpecial(uint8_t *rdram,
                              R5900Context *ctx,
                              PS2Runtime *runtime,
                              uint32_t pc,
                              uint32_t insn)
    {
        switch (functOf(insn))
        {
        case 0x08: // jr
            return branchTo(GPR_U32(ctx, rsOf(insn)));
        case 0x09: // jalr
            if (rdOf(insn) != 0u)
            {
                SET_GPR_U64(ctx, rdOf(insn), static_cast<uint64_t>(pc) + 8u);
            }
            return callTo(GPR_U32(ctx, rsOf(insn)));
        case 0x0A: // movz
            if (GPR_U64(ctx, rtOf(insn)) == 0u)
            {
                SET_GPR_U64(ctx, rdOf(insn), GPR_U64(ctx, rsOf(insn)));
            }
            return fallThrough();
        case 0x0B: // movn
            if (GPR_U64(ctx, rtOf(insn)) != 0u)
            {
                SET_GPR_U64(ctx, rdOf(insn), GPR_U64(ctx, rsOf(insn)));
            }
            return fallThrough();
        case 0x0F: // sync
            return fallThrough();
        default:
            break;
        }

        const uint32_t funct = functOf(insn);
        if (funct <= 0x07u || funct == 0x14u || funct == 0x16u || funct == 0x17u ||
            funct >= 0x38u)
        {
            return executeShift(rdram, ctx, runtime, pc, insn);
        }
        if (funct >= 0x10u && funct <= 0x1Bu)
        {
            return executeMultiply(rdram, ctx, runtime, pc, insn);
        }
        return executeArithmetic(rdram, ctx, runtime, pc, insn);
    }

    StepResult executeImmediate(uint8_t *rdram,
                                R5900Context *ctx,
                                PS2Runtime *runtime,
                                uint32_t pc,
                                uint32_t insn)
    {
        const uint32_t rs = rsOf(insn);
        const uint32_t rt = rtOf(insn);
        const uint32_t sum = GPR_U32(ctx, rs) + static_cast<uint32_t>(simmOf(insn));

        switch (opcodeOf(insn))
        {
        case 0x08: // addi
        case 0x09: // addiu
            SET_GPR_S32(ctx, rt, signExtend32(sum));
            return fallThrough();
        case 0x0A: // slti
            SET_GPR_S32(ctx, rt, GPR_S64(ctx, rs) < simmOf(insn) ? 1 : 0);
            return fallThrough();
        case 0x0B: // sltiu
            SET_GPR_S32(ctx,
                        rt,
                        GPR_U64(ctx, rs) < static_cast<uint64_t>(simmOf(insn)) ? 1 : 0);
            return fallThrough();
        case 0x0C: // andi
            SET_GPR_S32(ctx, rt, signExtend32(GPR_U32(ctx, rs) & uimmOf(insn)));
            return fallThrough();
        case 0x0D: // ori
            SET_GPR_S32(ctx, rt, signExtend32(GPR_U32(ctx, rs) | uimmOf(insn)));
            return fallThrough();
        case 0x0E: // xori
            SET_GPR_S32(ctx, rt, signExtend32(GPR_U32(ctx, rs) ^ uimmOf(insn)));
            return fallThrough();
        case 0x0F: // lui
            SET_GPR_S32(ctx, rt, static_cast<int32_t>(uimmOf(insn) << 16));
            return fallThrough();
        case 0x18: // daddi
        case 0x19: // daddiu
            SET_GPR_U64(ctx,
                        rt,
                        GPR_U64(ctx, rs) +
                            static_cast<uint64_t>(static_cast<int64_t>(simmOf(insn))));
            return fallThrough();
        default:
            break;
        }
        throw decodeError(pc, insn, "immediate opcode");
    }

    StepResult executeBranch(R5900Context *ctx, uint32_t pc, uint32_t insn)
    {
        const uint32_t rs = rsOf(insn);
        const uint32_t rt = rtOf(insn);
        const uint32_t offset = static_cast<uint32_t>(simmOf(insn)) << 2;
        const uint32_t taken = pc + 4u + offset;

        switch (opcodeOf(insn))
        {
        case 0x01: // REGIMM
            switch (rt)
            {
            case 0x00: // bltz
            case 0x10: // bltzal
                if (rt == 0x10u)
                {
                    SET_GPR_U64(ctx, 31, static_cast<uint64_t>(pc) + 8u);
                }
                return GPR_S64(ctx, rs) < 0 ? branchTo(taken) : fallThrough();
            case 0x01: // bgez
            case 0x11: // bgezal
                if (rt == 0x11u)
                {
                    SET_GPR_U64(ctx, 31, static_cast<uint64_t>(pc) + 8u);
                }
                return GPR_S64(ctx, rs) >= 0 ? branchTo(taken) : fallThrough();
            case 0x02: // bltzl
            case 0x12: // bltzall
                return GPR_S64(ctx, rs) < 0 ? branchTo(taken) : skipDelay();
            case 0x03: // bgezl
            case 0x13: // bgezall
                return GPR_S64(ctx, rs) >= 0 ? branchTo(taken) : skipDelay();
            default:
                break;
            }
            throw decodeError(pc, insn, "REGIMM rt");
        case 0x02: // j
            return branchTo(((pc + 4u) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2));
        case 0x03: // jal
            SET_GPR_U64(ctx, 31, static_cast<uint64_t>(pc) + 8u);
            return callTo(((pc + 4u) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2));
        case 0x04: // beq
            return GPR_U64(ctx, rs) == GPR_U64(ctx, rt) ? branchTo(taken) : fallThrough();
        case 0x05: // bne
            return GPR_U64(ctx, rs) != GPR_U64(ctx, rt) ? branchTo(taken) : fallThrough();
        case 0x06: // blez
            return GPR_S64(ctx, rs) <= 0 ? branchTo(taken) : fallThrough();
        case 0x07: // bgtz
            return GPR_S64(ctx, rs) > 0 ? branchTo(taken) : fallThrough();
        case 0x14: // beql
            return GPR_U64(ctx, rs) == GPR_U64(ctx, rt) ? branchTo(taken) : skipDelay();
        case 0x15: // bnel
            return GPR_U64(ctx, rs) != GPR_U64(ctx, rt) ? branchTo(taken) : skipDelay();
        case 0x16: // blezl
            return GPR_S64(ctx, rs) <= 0 ? branchTo(taken) : skipDelay();
        case 0x17: // bgtzl
            return GPR_S64(ctx, rs) > 0 ? branchTo(taken) : skipDelay();
        default:
            break;
        }
        throw decodeError(pc, insn, "branch opcode");
    }

    StepResult executeCop1(R5900Context *ctx, uint32_t pc, uint32_t insn)
    {
        const uint32_t fmt = rsOf(insn);
        const uint32_t ft = rtOf(insn);
        const uint32_t fs = rdOf(insn);
        const uint32_t fd = saOf(insn);
        const uint32_t funct = functOf(insn);

        if (fmt == 0x00u) // mfc1
        {
            int32_t bits = 0;
            std::memcpy(&bits, &ctx->f[fs], sizeof(bits));
            SET_GPR_S32(ctx, ft, bits);
            return fallThrough();
        }
        if (fmt == 0x02u) // cfc1
        {
            const int32_t val = (fs == 31u) ? static_cast<int32_t>(ctx->fcr31) : 0;
            SET_GPR_S32(ctx, ft, val);
            return fallThrough();
        }
        if (fmt == 0x04u) // mtc1
        {
            const uint32_t bits = GPR_U32(ctx, ft);
            std::memcpy(&ctx->f[fs], &bits, sizeof(bits));
            return fallThrough();
        }
        if (fmt == 0x06u) // ctc1
        {
            if (fs == 31u)
            {
                ctx->fcr31 = GPR_U32(ctx, ft);
            }
            return fallThrough();
        }
        if (fmt == 0x08u) // bc1*
        {
            const bool cond = (ctx->fcr31 & 0x00800000u) != 0u;
            const uint32_t target = pc + 4u + static_cast<uint32_t>(simmOf(insn) << 2);
            switch (ft)
            {
            case 0x00: // bc1f
                return !cond ? branchTo(target) : fallThrough();
            case 0x01: // bc1t
                return cond ? branchTo(target) : fallThrough();
            case 0x02: // bc1fl
                return !cond ? branchTo(target) : skipDelay();
            case 0x03: // bc1tl
                return cond ? branchTo(target) : skipDelay();
            default:
                break;
            }
        }
        if (fmt == 0x10u) // FMT.S
        {
            auto setCond = [ctx](bool cond)
            {
                if (cond)
                {
                    ctx->fcr31 |= 0x00800000u;
                }
                else
                {
                    ctx->fcr31 &= ~0x00800000u;
                }
            };
            switch (funct)
            {
            case 0x00: ctx->f[fd] = ctx->f[fs] + ctx->f[ft]; return fallThrough();
            case 0x01: ctx->f[fd] = ctx->f[fs] - ctx->f[ft]; return fallThrough();
            case 0x02: ctx->f[fd] = ctx->f[fs] * ctx->f[ft]; return fallThrough();
            case 0x03: ctx->f[fd] = ctx->f[fs] / ctx->f[ft]; return fallThrough();
            case 0x04: ctx->f[fd] = std::sqrt(ctx->f[ft]); return fallThrough();
            case 0x05: ctx->f[fd] = std::fabs(ctx->f[fs]); return fallThrough();
            case 0x06: ctx->f[fd] = ctx->f[fs]; return fallThrough();
            case 0x07: ctx->f[fd] = -ctx->f[fs]; return fallThrough();
            case 0x16: ctx->f[fd] = ctx->f[fs] / std::sqrt(ctx->f[ft]); return fallThrough();
            case 0x18: ctx->f_acc = ctx->f[fs] + ctx->f[ft]; return fallThrough();
            case 0x19: ctx->f_acc = ctx->f[fs] - ctx->f[ft]; return fallThrough();
            case 0x1A: ctx->f_acc = ctx->f[fs] * ctx->f[ft]; return fallThrough();
            case 0x1C: ctx->f[fd] = ctx->f_acc + ctx->f[fs] * ctx->f[ft]; return fallThrough();
            case 0x1D: ctx->f[fd] = ctx->f_acc - ctx->f[fs] * ctx->f[ft]; return fallThrough();
            case 0x1E: ctx->f_acc += ctx->f[fs] * ctx->f[ft]; return fallThrough();
            case 0x1F: ctx->f_acc -= ctx->f[fs] * ctx->f[ft]; return fallThrough();
            case 0x24:
            {
                const int32_t v = static_cast<int32_t>(ctx->f[fs]);
                std::memcpy(&ctx->f[fd], &v, sizeof(v));
                return fallThrough();
            }
            case 0x28: ctx->f[fd] = (ctx->f[fs] > ctx->f[ft]) ? ctx->f[fs] : ctx->f[ft]; return fallThrough();
            case 0x29: ctx->f[fd] = (ctx->f[fs] < ctx->f[ft]) ? ctx->f[fs] : ctx->f[ft]; return fallThrough();
            case 0x30: setCond(false); return fallThrough();
            case 0x32: setCond(ctx->f[fs] == ctx->f[ft]); return fallThrough();
            case 0x34: setCond(ctx->f[fs] < ctx->f[ft]); return fallThrough();
            case 0x36: setCond(ctx->f[fs] <= ctx->f[ft]); return fallThrough();
            default:
                break;
            }
        }
        if (fmt == 0x14u && funct == 0x20u) // cvt.s.w
        {
            int32_t v = 0;
            std::memcpy(&v, &ctx->f[fs], sizeof(v));
            ctx->f[fd] = static_cast<float>(v);
            return fallThrough();
        }
        throw decodeError(pc, insn, "COP1 opcode");
    }
}
