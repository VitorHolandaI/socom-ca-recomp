#include "MiniTest.h"
#include "runtime/ps2_gamepad_mappings.h"

#include <string>

void register_ps2_gamepad_mappings_tests()
{
    MiniTest::Case("PS2GamepadMappings", [](TestCase &tc)
    {
        tc.Run("ships the xpad layout for the 2f24:008f pad GLFW does not know", [](TestCase &t)
        {
            const std::string text = ps2_gamepad::mappingText(nullptr);
            t.IsTrue(text.rfind("03000000242f00008f00000004010000,", 0) == 0, "GUID of the pad leads the line");
            t.IsTrue(text.find(",a:b0,b:b1,x:b2,y:b3,") != std::string::npos, "face buttons");
            t.IsTrue(text.find(",lefttrigger:a2,rightx:a3,righty:a4,righttrigger:a5,") != std::string::npos,
                     "xpad axis order");
            t.IsTrue(text.find("platform:Linux,") != std::string::npos, "GLFW filters by platform");
        });

        tc.Run("SDL_GAMECONTROLLERCONFIG lines come last so they win", [](TestCase &t)
        {
            const std::string builtin = ps2_gamepad::mappingText(nullptr);
            t.IsTrue(ps2_gamepad::mappingText("") == builtin, "empty env adds nothing");
            const std::string text = ps2_gamepad::mappingText("abc,My Pad,a:b1,platform:Linux,");
            t.IsTrue(text == builtin + "\nabc,My Pad,a:b1,platform:Linux,", "user line appended on its own line");
        });
    });
}
