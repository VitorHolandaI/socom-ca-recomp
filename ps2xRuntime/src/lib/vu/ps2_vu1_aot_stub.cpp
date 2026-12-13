#include "runtime/ps2_vu0_direct.h"
#include "runtime/ps2_vu1.h"

// Used when the build has no generated microprogram: nothing is ever compiled.
uint64_t VU1Interpreter::compiledCodeHash()
{
    return 0u;
}

VU1Interpreter::StepOutcome VU1Interpreter::runCompiledPair(const RunContext &)
{
    return StepOutcome::NotCompiled;
}

bool VU1Interpreter::hasCompiledVu0(uint64_t)
{
    return false;
}

VU1Interpreter::StepOutcome VU1Interpreter::runCompiledVu0(uint64_t, const RunContext &)
{
    return StepOutcome::NotCompiled;
}

bool vu0RunDirect(uint64_t, uint32_t, vu0direct::Regs &)
{
    return false;
}
