#ifndef PS2RECOMP_VU0_MACRO_FLAGS_CODEGEN_H
#define PS2RECOMP_VU0_MACRO_FLAGS_CODEGEN_H

#include <string>
#include <vector>

namespace ps2recomp
{
    struct Instruction;

    // Verdadeiro se a função lê status ou MAC do VU0 (CFC2 vi16/vi17).
    bool readsVu0MacFlags(const std::vector<Instruction> &instructions);

    // Linha que registra os flags de uma conta FMAC macro, ou "" se não for uma.
    std::string vu0MacFlagUpdate(const Instruction &inst);
}

#endif
