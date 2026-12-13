#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>

namespace ps2x::iop::detail
{
    // Expands a guest printf format with 32-bit argument words, so an IRX's
    // own error text shows its numbers. Example:
    // formatGuestPrintf("cause %d", nextWord, readString) -> "cause -1"
    inline std::string formatGuestPrintf(std::string_view format,
                                         const std::function<uint32_t()> &nextWord,
                                         const std::function<std::string(uint32_t)> &readString)
    {
        std::string out;
        for (size_t i = 0u; i < format.size(); ++i)
        {
            if (format[i] != '%')
            {
                out.push_back(format[i]);
                continue;
            }
            size_t end = i + 1u;
            while (end < format.size() && std::string_view("-+ #0123456789.").find(format[end]) != std::string_view::npos)
                ++end;
            const std::string flags(format.substr(i + 1u, end - i - 1u));
            while (end < format.size() && (format[end] == 'l' || format[end] == 'h'))
                ++end;
            const char conversion = end < format.size() ? format[end] : '\0';
            char text[64]{};
            if (conversion == '%')
                out.push_back('%');
            else if (conversion == 's')
                out += readString(nextWord());
            else if (conversion == 'p')
                out += (std::snprintf(text, sizeof(text), "0x%x", nextWord()), text);
            else if (std::string_view("diuxXc").find(conversion) != std::string_view::npos && conversion != '\0')
            {
                const std::string spec = "%" + flags + conversion;
                const uint32_t word = nextWord();
                if (conversion == 'd' || conversion == 'i')
                    std::snprintf(text, sizeof(text), spec.c_str(), static_cast<int32_t>(word));
                else
                    std::snprintf(text, sizeof(text), spec.c_str(), word);
                out += text;
            }
            else
            {
                // Unknown conversion: keep the text and consume nothing.
                out += format.substr(i, std::min(end + 1u, format.size()) - i);
            }
            i = end;
        }
        return out;
    }
}
