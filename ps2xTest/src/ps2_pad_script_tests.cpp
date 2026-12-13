#include "MiniTest.h"
#include "runtime/ps2_pad_script.h"

#include <stdexcept>
#include <string>

namespace
{
    std::string rejection(const char *text)
    {
        try
        {
            const PadScript script(text);
        }
        catch (const std::invalid_argument &error)
        {
            return error.what();
        }
        return {};
    }

    uint32_t at(const PadScript &script, uint64_t tick)
    {
        return script.buttonsAt(tick).value_or(0u);
    }
}

void register_ps2_pad_script_tests()
{
    MiniTest::Case("PS2PadScript", [](TestCase &tc)
    {
        tc.Run("waits, taps and holds follow one another", [](TestCase &t)
        {
            const PadScript script("w10 left cross*4  r1+l1");
            t.Equals(script.lengthTicks(), static_cast<uint64_t>(10u + 12u + 4u + 12u), "total length");
            t.Equals(at(script, 0u), 0xFFFFu, "waiting: nothing pressed");
            t.Equals(at(script, 9u), 0xFFFFu, "last tick of the wait");
            t.Equals(at(script, 10u), 0xFF7Fu, "Left down");
            t.Equals(at(script, 15u), 0xFF7Fu, "for six ticks");
            t.Equals(at(script, 16u), 0xFFFFu, "then released");
            t.Equals(at(script, 22u), 0xBFFFu, "Cross held");
            t.Equals(at(script, 25u), 0xBFFFu, "four ticks");
            t.Equals(at(script, 26u), 0xF3FFu, "R1 and L1 together, with no release before them");
            t.Equals(at(script, 32u), 0xFFFFu, "tap released");
            t.IsFalse(script.buttonsAt(38u).has_value(), "over: the pad is left alone");
        });

        tc.Run("an empty script presses nothing", [](TestCase &t)
        {
            const PadScript script("");
            t.Equals(script.lengthTicks(), static_cast<uint64_t>(0u), "no steps");
            t.IsFalse(script.buttonsAt(0u).has_value(), "pad left alone");
        });

        tc.Run("walk pushes the left stick forward, alone or with a button", [](TestCase &t)
        {
            const PadScript script("w2 walk*3 walk+r1*2");
            t.IsFalse(script.walkingAt(1u), "waiting");
            t.IsTrue(script.walkingAt(2u), "walking");
            t.IsTrue(at(script, 3u) == PadScript::kNoButtons, "walk presses no button");
            t.IsTrue(script.walkingAt(5u) && at(script, 5u) != PadScript::kNoButtons, "walking and firing");
            t.IsFalse(script.walkingAt(7u), "script over");
        });

        tc.Run("a bad token is named in the error", [](TestCase &t)
        {
            t.IsTrue(rejection("w10 jump").find("'jump'") != std::string::npos, "unknown button");
            t.IsTrue(rejection("cross*0").find("'cross*0'") != std::string::npos, "zero ticks");
            t.IsTrue(rejection("w99999999").find("'w99999999'") != std::string::npos, "too long a wait");
            t.IsTrue(rejection("cross+").empty(), "a trailing plus adds nothing");
            t.IsTrue(rejection("left+jump").find("'left+jump'") != std::string::npos, "bad half of a combo");
        });
    });
}
