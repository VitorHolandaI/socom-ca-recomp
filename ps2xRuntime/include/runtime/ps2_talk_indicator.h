#pragma once

#include <atomic>
#include <optional>
#include <string>

namespace ps2_mic
{
    // Written by the pad and mic threads, read by the host window overlay.
    struct Ps2TalkIndicator
    {
        std::atomic<bool> talkHeld{false};
        std::atomic<bool> micOpen{false};
        std::atomic<bool> recording{false};
        std::atomic<int> levelPercent{0};
    };

    inline Ps2TalkIndicator &sharedTalkIndicator()
    {
        static Ps2TalkIndicator indicator;
        return indicator;
    }

    struct Ps2TalkBanner
    {
        std::string text;
        int levelPercent = 0;
    };

    // Nothing to show unless voice is on and the talk button is down.
    inline std::optional<Ps2TalkBanner> talkBanner(const Ps2TalkIndicator &indicator)
    {
        if (!indicator.micOpen.load() || !indicator.talkHeld.load())
            return std::nullopt;
        if (!indicator.recording.load())
            return Ps2TalkBanner{"MIC: aguarde", 0};
        return Ps2TalkBanner{"MIC: FALE", indicator.levelPercent.load()};
    }
}
