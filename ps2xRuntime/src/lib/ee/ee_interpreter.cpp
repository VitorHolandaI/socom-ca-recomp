// Control flow for the EE interpreter: fetch, delay slots, calls, return.
//
// The interpreter runs one runtime-built function at a time. A `jal` inside it
// is delegated to dispatchGuestBranch, so a callee that does have a recompiled
// body runs natively -- syscalls, yields and all -- instead of being decoded
// here. The run ends when the pc lands on an address that has a recompiled
// body, which covers both `jr ra` back to the caller and a tail jump into
// normal code; that also makes the interpreter resumable, because the scheduler
// can drop it at any point and re-enter at whatever pc the stub resumes on.

#include "ee_internal.h"

#include "ps2_runtime_macros.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace ps2_ee_interp
{
    namespace
    {
        // A runaway interpretation is a bug in the caller, not a slow path, so
        // the cap is only a backstop against looping inside one stub.
        constexpr uint32_t kMaxInstructions = 1u << 20;
        // Mutual recursion between runtime-built stubs would otherwise blow
        // the host stack long before any instruction cap is reached.
        constexpr int kMaxNesting = 64;

        thread_local int g_nesting = 0;

        bool interpreterEnabled()
        {
            static const bool enabled = std::getenv("PS2X_EE_INTERPRETER") == nullptr;
            return enabled;
        }

        void logFirstEntry(uint32_t pc)
        {
            static std::mutex mutex;
            static std::unordered_set<uint32_t> seen;
            std::lock_guard<std::mutex> lock(mutex);
            if (seen.insert(pc).second)
            {
                std::cerr << "[ee-interp] runtime-built code at 0x" << std::hex << pc
                          << std::dec << std::endl;
            }
        }

        detail::StepResult executeStep(uint8_t *rdram,
                                       R5900Context *ctx,
                                       PS2Runtime *runtime,
                                       uint32_t pc,
                                       uint32_t insn)
        {
            const uint32_t opcode = detail::opcodeOf(insn);

            if (opcode == 0x00u)
            {
                return detail::executeSpecial(rdram, ctx, runtime, pc, insn);
            }
            if (opcode == 0x01u || (opcode >= 0x02u && opcode <= 0x07u) ||
                (opcode >= 0x14u && opcode <= 0x17u))
            {
                return detail::executeBranch(ctx, pc, insn);
            }
            if ((opcode >= 0x08u && opcode <= 0x0Fu) || opcode == 0x18u ||
                opcode == 0x19u)
            {
                return detail::executeImmediate(rdram, ctx, runtime, pc, insn);
            }
            if (opcode == 0x11u)
            {
                return detail::executeCop1(ctx, pc, insn);
            }
            return detail::executeMemory(rdram, ctx, runtime, pc, insn);
        }

        // The delay slot runs before a branch takes effect, and a branch inside
        // one is an undefined encoding, so refuse it loudly.
        void runDelaySlot(uint8_t *rdram,
                          R5900Context *ctx,
                          PS2Runtime *runtime,
                          uint32_t delayPc)
        {
            const uint32_t insn = READ32(delayPc);
            const detail::StepResult slot = executeStep(rdram, ctx, runtime, delayPc, insn);
            if (slot.flow != detail::Flow::Next)
            {
                throw std::runtime_error("EE interpreter: branch in the delay slot at pc=0x" +
                                         std::to_string(delayPc));
            }
        }

        // False means the callee yielded or the runtime stopped, so the
        // scheduler owns the pc again and this run must not continue.
        bool runCallee(uint8_t *rdram,
                       R5900Context *ctx,
                       PS2Runtime *runtime,
                       uint32_t callPc,
                       uint32_t target)
        {
            return runtime->dispatchGuestBranch(rdram,
                                                ctx,
                                                target,
                                                callPc,
                                                callPc + 8u,
                                                PS2Runtime::GuestBranchKind::DirectCall,
                                                "JAL");
        }

        Outcome runLoop(uint8_t *rdram,
                        R5900Context *ctx,
                        PS2Runtime *runtime,
                        uint32_t entryPc)
        {
            const uint32_t returnPc = GPR_U32(ctx, 31);
            uint32_t pc = entryPc;

            for (uint32_t steps = 0u; steps < kMaxInstructions; ++steps)
            {
                const uint32_t insn = READ32(pc);
                const detail::StepResult step = executeStep(rdram, ctx, runtime, pc, insn);

                if (step.flow == detail::Flow::Next)
                {
                    pc += 4u;
                }
                else if (step.flow == detail::Flow::SkipDelay)
                {
                    pc += 8u;
                }
                else
                {
                    runDelaySlot(rdram, ctx, runtime, pc + 4u);
                    if (step.flow == detail::Flow::Call)
                    {
                        if (!runCallee(rdram, ctx, runtime, pc, step.target))
                        {
                            return Outcome::Yielded;
                        }
                        pc += 8u;
                    }
                    else
                    {
                        pc = step.target;
                    }
                }

                if ((pc == returnPc && returnPc != entryPc) || runtime->hasFunction(pc))
                {
                    ctx->pc = pc;
                    return Outcome::Completed;
                }
            }

            throw std::runtime_error("EE interpreter: instruction budget exhausted at pc=0x" +
                                     std::to_string(entryPc));
        }
    }

    Outcome runCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entryPc)
    {
        if (!interpreterEnabled() || !rdram || !runtime || !ctx || entryPc == 0u ||
            (entryPc & 3u) != 0u)
        {
            return Outcome::Unavailable;
        }
        if (g_nesting >= kMaxNesting)
        {
            throw std::runtime_error("EE interpreter: nesting limit reached at pc=0x" +
                                     std::to_string(entryPc));
        }

        logFirstEntry(entryPc);
        ++g_nesting;
        struct NestingGuard
        {
            ~NestingGuard() { --g_nesting; }
        } guard;
        return runLoop(rdram, ctx, runtime, entryPc);
    }
}
