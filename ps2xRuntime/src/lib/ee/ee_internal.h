// Shared pieces of the EE interpreter.
//
// Nothing here is part of the runtime's public surface: ps2_runtime.cpp only
// calls ps2_ee_interp::runCall(). The split exists so each translation unit
// stays small and every function keeps one job -- decode in ee_alu.cpp, memory
// in ee_memory.cpp, control flow in ee_interpreter.cpp.

#pragma once

#include "ps2_runtime.h"

#include <cstdint>
#include <stdexcept>

namespace ps2_ee_interp
{
    enum class Outcome
    {
        Completed,  // ran to a return: ctx->pc is where execution continues
        Yielded,    // a callee handed control back to the scheduler
        Unavailable // disabled, or the address is not interpretable
    };

    // Runs one runtime-built function starting at entryPc. Only
    // PS2Runtime::dispatchGuestBranch calls this, when the target has no
    // recompiled body.
    Outcome runCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entryPc);

    namespace detail
    {
        enum class Flow
        {
            Next,      // continue at pc + 4
            Branch,    // run the delay slot at pc + 4, then jump
            SkipDelay, // untaken likely branch: resume at pc + 8
            Call       // run the delay slot, then invoke the target
        };

        struct StepResult
        {
            Flow flow = Flow::Next;
            uint32_t target = 0u;
        };

        // R5900 instruction fields.
        inline uint32_t opcodeOf(uint32_t insn) { return insn >> 26; }
        inline uint32_t rsOf(uint32_t insn) { return (insn >> 21) & 0x1Fu; }
        inline uint32_t rtOf(uint32_t insn) { return (insn >> 16) & 0x1Fu; }
        inline uint32_t rdOf(uint32_t insn) { return (insn >> 11) & 0x1Fu; }
        inline uint32_t saOf(uint32_t insn) { return (insn >> 6) & 0x1Fu; }
        inline uint32_t functOf(uint32_t insn) { return insn & 0x3Fu; }

        inline int32_t simmOf(uint32_t insn)
        {
            return static_cast<int32_t>(static_cast<int16_t>(insn & 0xFFFFu));
        }

        inline uint32_t uimmOf(uint32_t insn) { return insn & 0xFFFFu; }

        inline StepResult fallThrough() { return StepResult{Flow::Next, 0u}; }

        inline StepResult branchTo(uint32_t target)
        {
            return StepResult{Flow::Branch, target};
        }

        inline StepResult skipDelay() { return StepResult{Flow::SkipDelay, 0u}; }

        inline StepResult callTo(uint32_t target)
        {
            return StepResult{Flow::Call, target};
        }

        // Thrown when the interpreter meets something it cannot execute. The
        // message carries the pc and the raw instruction so the gap is obvious.
        std::runtime_error decodeError(uint32_t pc, uint32_t insn, const char *what);

        StepResult executeSpecial(uint8_t *rdram,
                                  R5900Context *ctx,
                                  PS2Runtime *runtime,
                                  uint32_t pc,
                                  uint32_t insn);

        StepResult executeImmediate(uint8_t *rdram,
                                    R5900Context *ctx,
                                    PS2Runtime *runtime,
                                    uint32_t pc,
                                    uint32_t insn);

        StepResult executeBranch(R5900Context *ctx, uint32_t pc, uint32_t insn);

        StepResult executeCop1(R5900Context *ctx, uint32_t pc, uint32_t insn);

        StepResult executeMemory(uint8_t *rdram,
                                 R5900Context *ctx,
                                 PS2Runtime *runtime,
                                 uint32_t pc,
                                 uint32_t insn);
    } // namespace detail
} // namespace ps2_ee_interp
