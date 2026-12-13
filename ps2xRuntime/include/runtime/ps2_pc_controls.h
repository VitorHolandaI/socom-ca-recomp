#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace ps2_pccontrols
{
    inline constexpr float kMinMoveScale = 0.25f;
    inline constexpr float kMaxMoveScale = 1.00f;
    inline constexpr float kWheelStep = 0.10f;
    inline constexpr float kRightStickDeadzone = 0.18f;
    inline constexpr float kIdlePaceAlpha = 0.45f;
    inline constexpr double kPaceFadeStartSec = 1.1;
    inline constexpr double kPaceFadeEndSec = 1.5;
    inline constexpr double kAdsPulseSec = 0.08;
    inline constexpr double kAdsPulseGapSec = 0.06;
    inline constexpr double kCrouchTapSec = 0.06;
    inline constexpr double kFireModeHoldSec = 0.35;
    inline constexpr double kFireTapMinSec = 0.05;
    inline constexpr float kDefaultCameraSideOffset = 8.0f;
    inline constexpr float kDefaultAdsSensScale = 0.50f;

    inline float parseAdsSensScale(const char *raw)
    {
        if (!raw || !*raw)
            return kDefaultAdsSensScale;
        const float val = std::strtof(raw, nullptr);
        if (!(val > 0.0f))
            return kDefaultAdsSensScale;
        return std::clamp(val, 0.10f, 1.00f);
    }

    inline float adsMouseScale(int adsLevel, float level1Scale = kDefaultAdsSensScale)
    {
        if (adsLevel <= 0)
            return 1.0f;
        const float lv1 = std::clamp(level1Scale, 0.10f, 1.00f);
        return (adsLevel == 1) ? lv1 : (lv1 * 0.5f);
    }

    struct AdsPulse
    {
        bool zoomIn = false;
        bool zoomOut = false;
    };

    struct AdsHoldToToggle
    {
        bool held = false;
        int level = 0;
        bool activeZoomIn = false;
        int zoomOutPulsesRemaining = 0;
        double pulseStartSec = -1.0;
        double pulseEndSec = -1.0;

        AdsPulse update(bool rightDown, bool holdMode, double nowSec, int maxZoomLevels = 2)
        {
            const int maxLv = std::clamp(maxZoomLevels, 1, 2);
            if (holdMode)
            {
                if (rightDown != held)
                {
                    held = rightDown;
                    level = rightDown ? 1 : 0;
                    activeZoomIn = rightDown;
                    zoomOutPulsesRemaining = 0;
                    pulseStartSec = nowSec;
                    pulseEndSec = nowSec + kAdsPulseSec;
                }
            }
            else
            {
                if (rightDown && !held)
                {
                    if (level < maxLv)
                    {
                        ++level;
                        activeZoomIn = true;
                        zoomOutPulsesRemaining = 0;
                        pulseStartSec = nowSec;
                        pulseEndSec = nowSec + kAdsPulseSec;
                    }
                    else
                    {
                        activeZoomIn = false;
                        zoomOutPulsesRemaining = level;
                        level = 0;
                        pulseStartSec = nowSec;
                        pulseEndSec = nowSec + kAdsPulseSec;
                    }
                }
                held = rightDown;
            }
            if (!activeZoomIn && zoomOutPulsesRemaining > 0 && nowSec >= pulseEndSec)
            {
                --zoomOutPulsesRemaining;
                if (zoomOutPulsesRemaining > 0)
                {
                    pulseStartSec = pulseEndSec + kAdsPulseGapSec;
                    pulseEndSec = pulseStartSec + kAdsPulseSec;
                }
            }
            if (nowSec >= pulseStartSec && nowSec < pulseEndSec)
                return AdsPulse{activeZoomIn, !activeZoomIn};
            return AdsPulse{};
        }

        void reset()
        {
            held = false;
            level = 0;
            activeZoomIn = false;
            zoomOutPulsesRemaining = 0;
            pulseStartSec = -1.0;
            pulseEndSec = -1.0;
        }
    };

    struct CrouchTapPulse
    {
        bool held = false;
        double pulseUntilSec = -1.0;

        bool update(bool down, double nowSec)
        {
            if (down && !held)
                pulseUntilSec = nowSec + kCrouchTapSec;
            held = down;
            return nowSec < pulseUntilSec;
        }

        void reset()
        {
            held = false;
            pulseUntilSec = -1.0;
        }
    };

    struct HoldMinPulse
    {
        bool held = false;
        double holdUntilSec = -1.0;

        bool update(bool down, double nowSec, double minHoldSec)
        {
            if (down && !held)
                holdUntilSec = nowSec + minHoldSec;
            held = down;
            return down || nowSec < holdUntilSec;
        }

        void reset()
        {
            held = false;
            holdUntilSec = -1.0;
        }
    };

    enum class CameraShoulder : uint8_t
    {
        Center = 0,
        Right = 1,
        Left = 2
    };

    inline CameraShoulder cycleCameraShoulder(CameraShoulder mode)
    {
        switch (mode)
        {
        case CameraShoulder::Center:
            return CameraShoulder::Right;
        case CameraShoulder::Right:
            return CameraShoulder::Left;
        case CameraShoulder::Left:
        default:
            return CameraShoulder::Center;
        }
    }

    inline const char *cameraShoulderLabel(CameraShoulder mode)
    {
        switch (mode)
        {
        case CameraShoulder::Right:
            return "CAM R";
        case CameraShoulder::Left:
            return "CAM L";
        case CameraShoulder::Center:
        default:
            return "CAM C";
        }
    }

    inline CameraShoulder parseCameraShoulder(const char *raw)
    {
        if (!raw || !*raw)
            return CameraShoulder::Center;
        const char ch = raw[0];
        if (ch == 'r' || ch == 'R' || ch == '1')
            return CameraShoulder::Right;
        if (ch == 'l' || ch == 'L' || ch == '2')
            return CameraShoulder::Left;
        return CameraShoulder::Center;
    }

    inline float parseCameraOffset(const char *raw)
    {
        if (!raw || !*raw)
            return kDefaultCameraSideOffset;
        const float val = std::strtof(raw, nullptr);
        if (!(val > 0.0f))
            return kDefaultCameraSideOffset;
        return std::clamp(val, 2.0f, 65.0f);
    }

    inline constexpr float kDefaultCameraGlideSec = 0.35f;

    inline float shoulderTargetX(CameraShoulder mode, float sideOffset)
    {
        if (mode == CameraShoulder::Center)
            return 0.0f;
        return mode == CameraShoulder::Right ? sideOffset : -sideOffset;
    }

    inline float parseCameraGlide(const char *raw)
    {
        if (!raw || !*raw)
            return kDefaultCameraGlideSec;
        char *end = nullptr;
        const float seconds = std::strtof(raw, &end);
        if (end == raw || !(seconds >= 0.0f))
            return kDefaultCameraGlideSec;
        return std::min(seconds, 2.0f);
    }

    // Critically damped spring, exact solution: eases out and in, never passes
    // the target from rest, and keeps momentum if the target flips mid-way.
    struct ShoulderGlide
    {
        float x = 0.0f;
        float velocity = 0.0f;
        bool primed = false;

        float advance(float target, float dt, float settleSec)
        {
            if (!primed || settleSec <= 0.0f)
            {
                primed = true;
                velocity = 0.0f;
                return x = target;
            }
            if (!(dt > 0.0f))
                return x;
            const float step = std::min(dt, 0.1f);
            // 5.8 / settleSec leaves about 2% of the distance after settleSec.
            const float omega = 5.8f / settleSec;
            const float gap = x - target;
            const float pull = velocity + omega * gap;
            const float decay = std::exp(-omega * step);
            velocity = (velocity - omega * pull * step) * decay;
            return x = target + (gap + pull * step) * decay;
        }
    };

    // Shifts the soldier-local camera x that SOCOM hands to 0x29F710; the guest
    // still transforms and collides it, and keeps looking down the aim line.
    inline bool offsetCameraLocalX(uint8_t *rdram, size_t rdramSize, uint32_t vecAddr, float shift)
    {
        const size_t at = vecAddr & 0x1FFFFFFFu;
        if (!rdram || at + sizeof(float) > rdramSize)
            return false;
        float x = 0.0f;
        std::memcpy(&x, rdram + at, sizeof(x));
        x += shift;
        std::memcpy(rdram + at, &x, sizeof(x));
        return true;
    }

    struct PcControlsState
    {
        float moveScale = kMaxMoveScale;
        double lastPaceChangeSec = -10.0;
    };

    inline void adjustMoveScale(PcControlsState &state, int32_t wheelDelta, double nowSec)
    {
        if (wheelDelta == 0)
            return;
        const float next = state.moveScale + static_cast<float>(wheelDelta) * kWheelStep;
        state.moveScale = std::clamp(next, kMinMoveScale, kMaxMoveScale);
        state.lastPaceChangeSec = nowSec;
    }

    inline void scaleLeftStick(float &ax, float &ay, float moveScale, bool sprintHeld)
    {
        if (ax == 0.0f && ay == 0.0f)
            return;
        if (ax != 0.0f && ay != 0.0f)
        {
            constexpr float kInvSqrt2 = 0.70710678f;
            ax *= kInvSqrt2;
            ay *= kInvSqrt2;
        }
        const float eff = sprintHeld ? kMaxMoveScale : std::clamp(moveScale, kMinMoveScale, kMaxMoveScale);
        ax *= eff;
        ay *= eff;
    }

    inline float remapWithDeadzone(float value, float deadzone)
    {
        if (value == 0.0f)
            return 0.0f;
        const float mag = std::min(std::fabs(value), 1.0f);
        const float mapped = deadzone + (1.0f - deadzone) * mag;
        return std::copysign(mapped, value);
    }

    inline void applyAntiDeadzone(float &rx, float &ry, float deadzone = kRightStickDeadzone)
    {
        rx = remapWithDeadzone(rx, deadzone);
        ry = remapWithDeadzone(ry, deadzone);
    }

    inline float paceMeterAlpha(const PcControlsState &state, double nowSec)
    {
        if (state.moveScale < 0.999f)
            return 1.0f;
        const double elapsed = nowSec - state.lastPaceChangeSec;
        if (elapsed <= kPaceFadeStartSec)
            return 1.0f;
        if (elapsed >= kPaceFadeEndSec)
            return kIdlePaceAlpha;
        const double t = (elapsed - kPaceFadeStartSec) / (kPaceFadeEndSec - kPaceFadeStartSec);
        return static_cast<float>(1.0 - t * (1.0 - kIdlePaceAlpha));
    }

    struct SharedPaceState
    {
        std::mutex mutex;
        PcControlsState state;
        float pendingMouseDx = 0.0f;
        float pendingMouseDy = 0.0f;
        int32_t pendingWheel = 0;
        CameraShoulder cameraShoulder = CameraShoulder::Center;
        double lastShoulderChangeSec = -10.0;
        bool shoulderInitialized = false;
    };

    inline SharedPaceState &sharedPaceState()
    {
        static SharedPaceState instance;
        return instance;
    }

    inline void addMouseDelta(SharedPaceState &shared, float dx, float dy)
    {
        if (dx == 0.0f && dy == 0.0f)
            return;
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.pendingMouseDx += dx;
        shared.pendingMouseDy += dy;
    }

    inline void takeMouseDelta(SharedPaceState &shared, float &dx, float &dy)
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        dx = shared.pendingMouseDx;
        dy = shared.pendingMouseDy;
        shared.pendingMouseDx = 0.0f;
        shared.pendingMouseDy = 0.0f;
    }

    // Raylib wheel notches wait here; Pad.cpp uses them only when evdev
    // has no pointer, so one notch is never counted by both sources.
    inline void addWheelDelta(SharedPaceState &shared, int32_t notches)
    {
        if (notches == 0)
            return;
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.pendingWheel += notches;
    }

    inline int32_t takeWheelDelta(SharedPaceState &shared)
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        const int32_t notches = shared.pendingWheel;
        shared.pendingWheel = 0;
        return notches;
    }

    inline void initSharedShoulder(SharedPaceState &shared, const char *envVal)
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        if (shared.shoulderInitialized)
            return;
        shared.cameraShoulder = parseCameraShoulder(envVal);
        shared.shoulderInitialized = true;
    }

    inline void cycleSharedShoulder(SharedPaceState &shared, double nowSec)
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.cameraShoulder = cycleCameraShoulder(shared.cameraShoulder);
        shared.lastShoulderChangeSec = nowSec;
        shared.shoulderInitialized = true;
    }

    inline void getSharedShoulder(SharedPaceState &shared, CameraShoulder &outMode, double &outLastChangeSec)
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        outMode = shared.cameraShoulder;
        outLastChangeSec = shared.lastShoulderChangeSec;
    }
}
