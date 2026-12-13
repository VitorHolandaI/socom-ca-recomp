#include "runtime/ps2_pad_script.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{
    constexpr uint64_t kMaxTicks = 10u * 60u * 60u; // ten minutes at 60 ticks a second

    constexpr std::array<std::pair<std::string_view, uint16_t>, 16> kButtonBits{{
        {"select", 1u << 0u}, {"l3", 1u << 1u}, {"r3", 1u << 2u}, {"start", 1u << 3u},
        {"up", 1u << 4u}, {"right", 1u << 5u}, {"down", 1u << 6u}, {"left", 1u << 7u},
        {"l2", 1u << 8u}, {"r2", 1u << 9u}, {"l1", 1u << 10u}, {"r1", 1u << 11u},
        {"triangle", 1u << 12u}, {"circle", 1u << 13u}, {"cross", 1u << 14u}, {"square", 1u << 15u},
    }};

    [[noreturn]] void reject(std::string_view token, std::string_view why)
    {
        throw std::invalid_argument("PS2X_PAD_SCRIPT: token inválido '" + std::string(token) + "' (" +
                                    std::string(why) + "), esperado wN, botão, botão*N ou a+b; botões: "
                                    "walk up down left right cross circle square triangle l1 l2 l3 r1 r2 r3 start select");
    }

    uint64_t parseTicks(std::string_view digits, std::string_view token)
    {
        uint64_t ticks = 0u;
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), ticks);
        if (error != std::errc{} || end != digits.data() + digits.size() || ticks == 0u || ticks > kMaxTicks)
            reject(token, "ticks de 1 a 36000");
        return ticks;
    }

    // "a+b" -> active-low mask with both pressed; "walk" is the stick, not a bit.
    uint16_t parseButtons(std::string_view names, std::string_view token, bool &walk)
    {
        uint16_t pressed = 0u;
        walk = false;
        while (!names.empty())
        {
            const size_t plus = names.find('+');
            const std::string_view name = names.substr(0u, plus);
            if (name == "walk")
            {
                walk = true;
                names = plus == std::string_view::npos ? std::string_view{} : names.substr(plus + 1u);
                continue;
            }
            const auto *const found = std::find_if(kButtonBits.begin(), kButtonBits.end(),
                                                   [&](const auto &entry) { return entry.first == name; });
            if (found == kButtonBits.end())
                reject(token, "botão desconhecido");
            pressed = static_cast<uint16_t>(pressed | found->second);
            names = plus == std::string_view::npos ? std::string_view{} : names.substr(plus + 1u);
        }
        return static_cast<uint16_t>(~pressed);
    }
}

PadScript::PadScript(std::string_view text)
{
    while (!text.empty())
    {
        const size_t space = text.find(' ');
        const std::string_view token = text.substr(0u, space);
        text = space == std::string_view::npos ? std::string_view{} : text.substr(space + 1u);
        if (token.empty())
            continue;
        if (token.front() == 'w' && token.size() > 1u && token[1] >= '0' && token[1] <= '9')
        {
            append(parseTicks(token.substr(1u), token), kNoButtons);
            continue;
        }
        const size_t star = token.find('*');
        bool walk = false;
        const uint16_t buttons = parseButtons(token.substr(0u, star), token, walk);
        if (star != std::string_view::npos)
        {
            append(parseTicks(token.substr(star + 1u), token), buttons, walk);
            continue;
        }
        // A tap ends released, so the next press is a fresh edge for the game.
        append(kTapTicks, buttons, walk);
        append(kTapTicks, kNoButtons);
    }
}

void PadScript::append(uint64_t ticks, uint16_t buttons, bool walk)
{
    m_lengthTicks += ticks;
    m_steps.push_back(Step{m_lengthTicks, buttons, walk});
}

const PadScript::Step *PadScript::stepAt(uint64_t tick) const
{
    const auto step = std::upper_bound(m_steps.begin(), m_steps.end(), tick,
                                       [](uint64_t value, const Step &entry) { return value < entry.endTick; });
    return step == m_steps.end() ? nullptr : &*step;
}

std::optional<uint16_t> PadScript::buttonsAt(uint64_t tick) const
{
    const Step *const step = stepAt(tick);
    if (step == nullptr)
        return std::nullopt;
    return step->buttons;
}

bool PadScript::walkingAt(uint64_t tick) const
{
    const Step *const step = stepAt(tick);
    return step != nullptr && step->walk;
}
