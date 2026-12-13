#include "runtime/ps2_vu0_direct.h"

#include "ps2_runtime.h"

#include <cstdio>
#include <cstring>

namespace vu0direct
{
    namespace
    {
        constexpr uint64_t kSummaryEveryRuns = 500000u;
        constexpr uint64_t kMaxDetailedReports = 8u;

        bool sameResult(const R5900Context &a, const R5900Context &b)
        {
            return std::memcmp(a.vu0_vf, b.vu0_vf, sizeof(a.vu0_vf)) == 0 &&
                   std::memcmp(a.vi, b.vi, sizeof(a.vi)) == 0 &&
                   std::memcmp(&a.vu0_acc, &b.vu0_acc, sizeof(a.vu0_acc)) == 0 &&
                   std::memcmp(&a.vu0_q, &b.vu0_q, sizeof(a.vu0_q)) == 0 &&
                   std::memcmp(&a.vu0_i, &b.vu0_i, sizeof(a.vu0_i)) == 0 &&
                   a.vu0_clip_flags == b.vu0_clip_flags && a.vu0_pc == b.vu0_pc &&
                   a.vu0_vpu_stat == b.vu0_vpu_stat;
        }
    }

    bool runOnContext(R5900Context *ctx, uint64_t codeHash, uint32_t startPC)
    {
        const VuRounding rounding;
        Regs regs{ctx->vu0_vf, ctx->vu0_acc, ctx->vi, ctx->vu0_q, ctx->vu0_i, 0u};
        if (!vu0RunDirect(codeHash, startPC, regs))
            return false;
        // The rest of what copyVu0StateToContext would have written.
        ctx->vu0_pc = regs.exitPc;
        ctx->vu0_tpc = regs.exitPc;
        ctx->vu0_clip_flags2 = ctx->vu0_clip_flags;
        ctx->vu0_vpu_stat &= 0xFF00u;
        ctx->vu0_vpu_stat2 = 0;
        ctx->vu0_vf[0] = vfZero();
        ctx->vi[0] = 0;
        return true;
    }

    void checkAgainst(const R5900Context &input, const R5900Context &interpreted,
                      uint64_t codeHash, uint32_t startPC)
    {
        static uint64_t runs = 0u;
        static uint64_t mismatches = 0u;
        R5900Context direct = input;
        if (!runOnContext(&direct, codeHash, startPC))
            return;
        if (!sameResult(direct, interpreted) && ++mismatches <= kMaxDetailedReports)
            std::fprintf(stderr, "[vu0-direct-check] DIVERGENCE run=%llu start=0x%x pc=0x%x/0x%x\n",
                         static_cast<unsigned long long>(runs), startPC, direct.vu0_pc, interpreted.vu0_pc);
        if (++runs % kSummaryEveryRuns == 0u)
            std::fprintf(stderr, "[vu0-direct-check] runs=%llu mismatches=%llu\n",
                         static_cast<unsigned long long>(runs),
                         static_cast<unsigned long long>(mismatches));
    }
}
