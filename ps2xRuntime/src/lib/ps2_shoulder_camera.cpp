#include "ps2_shoulder_camera.h"

#include "ps2_runtime.h"
#include "runtime/ps2_pc_controls.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace
{
    // SCUS-97545: place(cam, a1 = local position, a2 = aim offset, a3 = target).
    constexpr uint32_t kCameraPlaceFn = 0x0029F710u;

    PS2Runtime::RecompiledFunction g_guestPlace = nullptr;

    // PS2X_TRACE_CAMERA: the game's own local vectors every 60 frames, and every
    // frame while the shoulder is gliding.
    void traceNativeVectors(const uint8_t *rdram, uint32_t position, uint32_t aim, float dt,
                            const ps2_pccontrols::ShoulderGlide &glide)
    {
        static const bool enabled = std::getenv("PS2X_TRACE_CAMERA") != nullptr;
        static uint32_t calls = 0u;
        const size_t pos = position & 0x1FFFFFFFu, off = aim & 0x1FFFFFFFu;
        if (!enabled || (calls++ % 60u != 0u && std::fabs(glide.velocity) < 0.5f) || pos + 12u > PS2_RAM_SIZE || off + 12u > PS2_RAM_SIZE)
            return;
        float v[3] = {}, a[3] = {};
        std::memcpy(v, rdram + pos, sizeof(v));
        std::memcpy(a, rdram + off, sizeof(a));
        std::cerr << "[camera] local=(" << v[0] << ',' << v[1] << ',' << v[2] << ") aim=(" << a[0]
                  << ',' << a[1] << ',' << a[2] << ") dt=" << dt << " shift=" << glide.x << std::endl;
    }

    void placeWithShoulder(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // A resume in the middle of the function must not shift the vector again.
        if (ctx->pc == kCameraPlaceFn)
        {
            static const float offset =
                ps2_pccontrols::parseCameraOffset(std::getenv("PS2X_CAMERA_OFFSET"));
            static const float glideSec =
                ps2_pccontrols::parseCameraGlide(std::getenv("PS2X_CAMERA_GLIDE"));
            static ps2_pccontrols::ShoulderGlide glide;
            ps2_pccontrols::CameraShoulder mode = ps2_pccontrols::CameraShoulder::Center;
            double changedAt = 0.0;
            ps2_pccontrols::getSharedShoulder(ps2_pccontrols::sharedPaceState(), mode, changedAt);
            const uint32_t vec = getRegU32(ctx, 5);
            // f12 is the guest's frame time, so a paused game does not glide.
            const float dt = ctx->f[12];
            const float shift =
                glide.advance(ps2_pccontrols::shoulderTargetX(mode, offset), dt, glideSec);
            traceNativeVectors(rdram, vec, getRegU32(ctx, 6), dt, glide);
            static bool rejected = false;
            if (!ps2_pccontrols::offsetCameraLocalX(rdram, PS2_RAM_SIZE, vec, shift) && !rejected)
            {
                rejected = true;
                std::cerr << "[shoulder-camera] a1=0x" << std::hex << vec << std::dec
                          << " is not an RDRAM vector; camera left unchanged" << std::endl;
            }
        }
        g_guestPlace(rdram, ctx, runtime);
    }
}

namespace ps2_shoulder_camera
{
    void install(PS2Runtime &runtime)
    {
        if (std::getenv("PS2X_PC_CONTROLS") == nullptr)
            return;
        ps2_pccontrols::initSharedShoulder(ps2_pccontrols::sharedPaceState(),
                                           std::getenv("PS2X_CAMERA_SHOULDER"));
        g_guestPlace = runtime.lookupFunction(kCameraPlaceFn);
        if (!runtime.replaceFunction(kCameraPlaceFn, &placeWithShoulder))
            std::cerr << "[shoulder-camera] cannot wrap guest 0x29f710; shoulder swap disabled" << std::endl;
    }
}
