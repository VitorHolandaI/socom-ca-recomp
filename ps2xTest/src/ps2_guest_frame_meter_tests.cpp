#include "MiniTest.h"
#include "runtime/ps2_guest_frame_meter.h"

#include <array>
#include <cstring>
#include <stdexcept>
#include <string>

namespace
{
    constexpr uint32_t kRamBytes = 32u * 1024u * 1024u;

    std::string rejectionOf(const char *text)
    {
        try
        {
            guestframes::parseCounterAddress(text, kRamBytes);
        }
        catch (const std::invalid_argument &error)
        {
            return error.what();
        }
        return "";
    }
}

void register_ps2_guest_frame_meter_tests()
{
    MiniTest::Case("PS2GuestFrameMeter", [](TestCase &tc)
    {
        tc.Run("an unset variable means no counter", [](TestCase &t)
        {
            t.IsTrue(!guestframes::parseCounterAddress(nullptr, kRamBytes).has_value(), "null");
            t.IsTrue(!guestframes::parseCounterAddress("", kRamBytes).has_value(), "empty");
        });

        tc.Run("hex, decimal and kseg0 addresses give the RAM offset", [](TestCase &t)
        {
            t.Equals(guestframes::parseCounterAddress("0x78CBD0", kRamBytes).value(), 0x78CBD0u, "hex");
            t.Equals(guestframes::parseCounterAddress("7916496", kRamBytes).value(), 0x78CBD0u, "decimal");
            t.Equals(guestframes::parseCounterAddress("0x8078CBD0", kRamBytes).value(), 0x78CBD0u, "kseg0");
            t.Equals(guestframes::parseCounterAddress("0x1FFFFFC", kRamBytes).value(), 0x1FFFFFCu, "last word");
        });

        tc.Run("a bad address is rejected with the value and the format", [](TestCase &t)
        {
            for (const char *bad : {"abc", "0x78CBD0zz", "0x78CBD1", "0x2000000", "0x100000000"})
            {
                const std::string message = rejectionOf(bad);
                t.IsTrue(message.find(std::string("'") + bad + "'") != std::string::npos,
                         std::string("names the value: ") + bad);
                t.IsTrue(message.find("0x78CBD0") != std::string::npos, std::string("shows the format: ") + bad);
            }
        });

        tc.Run("frames are the counter steps between two samples", [](TestCase &t)
        {
            guestframes::FrameCounterWindow window;
            t.IsTrue(!window.framesSince(1000u, 0.5).has_value(), "the first sample has nothing to compare");
            t.Equals(window.framesSince(1015u, 0.5).value(), 15u, "15 loops");
            t.Equals(window.framesSince(1016u, 0.5).value(), 1u, "1 loop");
        });

        tc.Run("a still or rewound counter gives no frames", [](TestCase &t)
        {
            guestframes::FrameCounterWindow window;
            window.framesSince(1000u, 0.5);
            t.IsTrue(!window.framesSince(1000u, 0.5).has_value(), "the game loop is not running");
            t.IsTrue(!window.framesSince(400u, 0.5).has_value(), "a savestate load rewinds it");
            t.Equals(window.framesSince(430u, 1.0).value(), 30u, "counts again from the rewound value");
        });

        tc.Run("a jump no frame rate explains is a savestate load", [](TestCase &t)
        {
            guestframes::FrameCounterWindow window;
            window.framesSince(3u, 0.5);
            t.IsTrue(!window.framesSince(5300u, 0.5).has_value(), "5297 loops in half a second");
            t.Equals(window.framesSince(5315u, 0.5).value(), 15u, "counts again from the loaded value");
            t.Equals(window.framesSince(5315u + 240u, 0.5).value(), 240u, "the fastest rate accepted");
            t.IsTrue(!window.framesSince(6000u, 0.0).has_value(), "no time went by");
        });

        tc.Run("sampleFrames reads the counter from the guest RAM", [](TestCase &t)
        {
            std::array<uint8_t, 16> ram{};
            const auto setCounter = [&ram](uint32_t value) { std::memcpy(ram.data() + 8u, &value, sizeof(value)); };
            guestframes::FrameCounterWindow window;
            setCounter(70u);
            guestframes::sampleFrames(window, ram.data(), 8u, 0.5);
            setCounter(84u);
            t.Equals(guestframes::sampleFrames(window, ram.data(), 8u, 0.5).value(), 14u, "14 loops");
            setCounter(99u);
            t.IsTrue(!guestframes::sampleFrames(window, ram.data(), std::nullopt, 0.5).has_value(),
                     "no address, no frames");
        });
    });
}
