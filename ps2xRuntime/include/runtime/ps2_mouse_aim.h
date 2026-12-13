#pragma once

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace ps2_mouseaim
{
    // Time to pay out most of a small move; one game frame at 25 FPS.
    inline constexpr float kResponseSec = 0.04f;
    // A flick faster than the stick can turn keeps turning for at most this;
    // longer and the view overshoots after the hand has stopped.
    inline constexpr float kMaxCoastSec = 0.10f;
    // A stalled host loop must not drain the whole budget in one step.
    inline constexpr double kMaxStepSec = 0.1;
    // Below this many counts the stick rests, so the tail never creeps.
    inline constexpr float kRestCounts = 0.25f;

    struct Stick
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    // Mouse counts waiting to become right-stick deflection. Reading never
    // consumes: the budget drains by elapsed time, so every pad socket and
    // every poll rate sees the same stick (SOCOM opens two on port 0).
    class MouseAimBudget
    {
    public:
        explicit MouseAimBudget(float fullCountsPerSecond,
                                float responseSec = kResponseSec,
                                float maxCoastSec = kMaxCoastSec)
            : m_fullRate(fullCountsPerSecond),
              m_fullCounts(fullCountsPerSecond * responseSec),
              m_maxCounts(fullCountsPerSecond * maxCoastSec)
        {
            if (!(fullCountsPerSecond > 0.0f) || !(responseSec > 0.0f) || !(maxCoastSec > 0.0f))
                throw std::invalid_argument(
                    "MouseAimBudget invalido: taxa=" + std::to_string(fullCountsPerSecond) +
                    " resposta=" + std::to_string(responseSec) + " inercia=" + std::to_string(maxCoastSec) +
                    ", esperado tres floats > 0");
        }

        void add(float dx, float dy)
        {
            m_pendingX += dx;
            m_pendingY += dy;
            const float magnitude = std::hypot(m_pendingX, m_pendingY);
            if (magnitude <= m_maxCounts)
                return;
            m_pendingX *= m_maxCounts / magnitude;
            m_pendingY *= m_maxCounts / magnitude;
        }

        // Pays the previous stick for the elapsed time, then returns the new one.
        Stick advance(double nowSec)
        {
            const double elapsed = m_started ? std::clamp(nowSec - m_lastSec, 0.0, kMaxStepSec) : 0.0;
            m_started = true;
            m_lastSec = nowSec;
            const float paid = m_fullRate * static_cast<float>(elapsed);
            m_pendingX = towardZero(m_pendingX, m_stick.x * paid);
            m_pendingY = towardZero(m_pendingY, m_stick.y * paid);
            const float magnitude = std::hypot(m_pendingX, m_pendingY);
            if (magnitude < kRestCounts)
            {
                reset();
                return m_stick;
            }
            const float scale = 1.0f / std::max(magnitude, m_fullCounts);
            m_stick = Stick{m_pendingX * scale, m_pendingY * scale};
            return m_stick;
        }

        void reset()
        {
            m_pendingX = 0.0f;
            m_pendingY = 0.0f;
            m_stick = Stick{};
        }

    private:
        static float towardZero(float pending, float paid)
        {
            const float left = pending - paid;
            return (left > 0.0f) == (pending > 0.0f) ? left : 0.0f;
        }

        float m_fullRate;
        float m_fullCounts; // pending counts that mean full deflection
        float m_maxCounts;
        float m_pendingX = 0.0f;
        float m_pendingY = 0.0f;
        Stick m_stick{};
        double m_lastSec = 0.0;
        bool m_started = false;
    };
}
