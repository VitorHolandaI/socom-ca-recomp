#include "MiniTest.h"
#include "emulator/imports/iop_printf_format.h"

#include <cstdint>
#include <string>
#include <vector>

namespace
{
    std::string format(const char *text, std::vector<uint32_t> arguments)
    {
        size_t next = 0u;
        const auto nextWord = [&]() -> uint32_t
        { return next < arguments.size() ? arguments[next++] : 0u; };
        const auto readString = [](uint32_t address) -> std::string
        { return address == 0x1000u ? "LIBSD" : "?"; };
        return ps2x::iop::detail::formatGuestPrintf(text, nextWord, readString);
    }
}

void register_iop_printf_format_tests()
{
    MiniTest::Case("IopPrintfFormat", [](TestCase &tc)
    {
        tc.Run("integers come from the argument words in order", [](TestCase &t)
        {
            t.Equals(format("cause %d -> %u, %u", {0xFFFFFFFFu, 7u, 4000000000u}),
                     std::string("cause -1 -> 7, 4000000000"), "signed and unsigned");
            t.Equals(format("%x %X %08x %p", {0xBEEFu, 0xBEEFu, 0x1F9001A8u, 0x80u}),
                     std::string("beef BEEF 1f9001a8 0x80"), "hex with width");
            t.Equals(format("[%5d|%-4d|%ld]", {42u, 7u, 9u}), std::string("[   42|7   |9]"), "width and length");
        });

        tc.Run("strings and characters", [](TestCase &t)
        {
            t.Equals(format("%s v%c 100%%", {0x1000u, static_cast<uint32_t>('2')}),
                     std::string("LIBSD v2 100%"), "string, char and percent");
        });

        tc.Run("an unknown conversion is kept as text and eats no argument", [](TestCase &t)
        {
            t.Equals(format("%q %d", {5u}), std::string("%q 5"), "unknown conversion");
            t.Equals(format("fim %", {}), std::string("fim %"), "lone percent at the end");
        });
    });
}
