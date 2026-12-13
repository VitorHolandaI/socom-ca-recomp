#include "runtime/ps2_vu_rounding.h"

// Out of line on purpose: the compiler must not move float math across these.
#if defined(__x86_64__) && defined(__GNUC__)
#include <xmmintrin.h>

namespace
{
    constexpr uint32_t kSseTowardZero = 0x6000u;
    constexpr uint16_t kX87TowardZero = 0x0C00u;

    void loadX87Control(uint16_t word)
    {
        asm volatile("fldcw %0" ::"m"(word) : "memory");
    }
}

VuRoundTowardZero::VuRoundTowardZero() : m_savedSseControl(_mm_getcsr())
{
    uint16_t word = 0u;
    asm volatile("fnstcw %0" : "=m"(word));
    m_savedX87OrMode = word;
    loadX87Control(static_cast<uint16_t>(word | kX87TowardZero));
    _mm_setcsr(m_savedSseControl | kSseTowardZero);
}

VuRoundTowardZero::~VuRoundTowardZero()
{
    loadX87Control(static_cast<uint16_t>(m_savedX87OrMode));
    // Keep the exception flags raised inside the scope, as fesetround did.
    _mm_setcsr((_mm_getcsr() & ~kSseTowardZero) | (m_savedSseControl & kSseTowardZero));
}
#else
#include <cfenv>

VuRoundTowardZero::VuRoundTowardZero() : m_savedX87OrMode(std::fegetround())
{
    std::fesetround(FE_TOWARDZERO);
}

VuRoundTowardZero::~VuRoundTowardZero()
{
    std::fesetround(m_savedX87OrMode);
}
#endif
