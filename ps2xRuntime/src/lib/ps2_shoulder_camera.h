#pragma once

class PS2Runtime;

namespace ps2_shoulder_camera
{
    // Wraps SOCOM CA's third-person camera placement when PS2X_PC_CONTROLS is set.
    // Example: PS2_REGISTER_GAME_OVERRIDE(..., &ps2_shoulder_camera::install)
    void install(PS2Runtime &runtime);
}
