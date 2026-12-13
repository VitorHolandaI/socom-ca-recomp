#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ps2x::iop
{
    // What modload hands a module's _start(argc, argv): argv[0] is the path,
    // then every NUL-terminated string of the argument block.
    inline std::vector<std::string> moduleStartStrings(std::string_view path, std::span<const uint8_t> arguments)
    {
        std::vector<std::string> strings{std::string(path)};
        size_t start = 0u;
        for (size_t i = 0u; i < arguments.size(); ++i)
        {
            if (arguments[i] != 0u)
                continue;
            strings.emplace_back(reinterpret_cast<const char *>(arguments.data()) + start, i - start);
            start = i + 1u;
        }
        if (start < arguments.size())
            strings.emplace_back(reinterpret_cast<const char *>(arguments.data()) + start,
                                 arguments.size() - start);
        return strings;
    }

    inline uint32_t moduleArgvBytes(const std::vector<std::string> &strings)
    {
        uint32_t bytes = static_cast<uint32_t>((strings.size() + 1u) * sizeof(uint32_t));
        for (const std::string &text : strings)
            bytes += static_cast<uint32_t>(text.size() + 1u);
        return bytes;
    }

    // Pointer table (NULL-terminated) followed by the strings, as it must
    // sit at `guestAddress`.
    inline std::vector<uint8_t> packModuleArgv(const std::vector<std::string> &strings, uint32_t guestAddress)
    {
        std::vector<uint8_t> block(moduleArgvBytes(strings), 0u);
        uint32_t cursor = static_cast<uint32_t>((strings.size() + 1u) * sizeof(uint32_t));
        for (size_t i = 0u; i < strings.size(); ++i)
        {
            const uint32_t pointer = guestAddress + cursor;
            std::memcpy(block.data() + i * sizeof(uint32_t), &pointer, sizeof(pointer));
            std::memcpy(block.data() + cursor, strings[i].data(), strings[i].size());
            cursor += static_cast<uint32_t>(strings[i].size() + 1u);
        }
        return block;
    }
}
