#pragma once

#include <string>

// Raylib reads gamepads through GLFW's mapping table; a pad missing from it is
// "available" but reports every button and axis released.
namespace ps2_gamepad
{
    // 2f24:008f xpad clone: a=b0 ... same order the kernel xpad driver exposes.
    inline constexpr const char *kBuiltinMappings =
        "03000000242f00008f00000004010000,Generic X-Box pad (2f24:008f),"
        "a:b0,b:b1,x:b2,y:b3,leftshoulder:b4,rightshoulder:b5,back:b6,start:b7,guide:b8,"
        "leftstick:b9,rightstick:b10,leftx:a0,lefty:a1,lefttrigger:a2,rightx:a3,righty:a4,"
        "righttrigger:a5,dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,platform:Linux,";

    // Built-in lines plus the user's SDL_GAMECONTROLLERCONFIG, which GLFW
    // does not read by itself. Example: SetGamepadMappings(mappingText(env).c_str())
    inline std::string mappingText(const char *sdlConfig)
    {
        std::string text = kBuiltinMappings;
        if (sdlConfig != nullptr && sdlConfig[0] != '\0')
            text += std::string("\n") + sdlConfig;
        return text;
    }
}
