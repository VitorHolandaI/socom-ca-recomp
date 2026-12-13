#include "MiniTest.h"
#include "runtime/ps2_mic.h"
#include "runtime/ps2_mic_file.h"
#include "runtime/ps2_mic_meter.h"
#include "runtime/ps2_talk_indicator.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

void register_ps2_mic_tests()
{
    MiniTest::Case("PS2Mic", [](TestCase &tc)
    {
        tc.Run("ring buffer applies gain, clamps to int16, and drops oldest on overflow", [](TestCase &t)
        {
            ps2_mic::Ps2MicRingBuffer ring(4u);
            const std::array<int16_t, 5> in{100, -200, 30000, -30000, 400};
            ring.pushPcm(in.data(), in.size(), 2.0f);

            t.Equals(ring.availableBytes(), 8u, "capacity capped at 4 samples (8 bytes)");
            std::array<int16_t, 4> out{};
            const uint32_t readBytes = ring.popBytes(reinterpret_cast<uint8_t *>(out.data()), 16u);
            t.Equals(readBytes, 8u, "pop exact 8 bytes");
            t.Equals(static_cast<int32_t>(out[0]), -400, "oldest 100 dropped");
            t.Equals(static_cast<int32_t>(out[1]), 32767, "positive clamp");
            t.Equals(static_cast<int32_t>(out[2]), -32768, "negative clamp");
            t.Equals(static_cast<int32_t>(out[3]), 800, "latest sample scaled");
            t.Equals(ring.availableBytes(), 0u, "empty after pop");
        });

        tc.Run("synthetic headless mic returns 0 bytes when empty and only reads while recording", [](TestCase &t)
        {
            ps2_mic::Ps2MicDevice dev(false, 1.0f);
            t.IsTrue(dev.open(22050u, 1u, 16u), "headless open succeeds");
            const std::array<int16_t, 2> samples{500, -500};
            dev.ringForTesting().pushPcm(samples.data(), samples.size(), 1.0f);

            std::array<uint8_t, 16> buf{};
            t.Equals(dev.readRecording(buf.data(), 16u), 0u, "not recording -> 0 bytes");

            dev.setRecording(true);
            t.Equals(dev.readRecording(buf.data(), 16u), 4u, "recording -> exact 4 bytes");
            t.Equals(dev.readRecording(buf.data(), 16u), 0u, "empty -> 0 bytes (never pads silence)");
            dev.close();
        });

        tc.Run("meter reports once a second what the mic captured and the game read", [](TestCase &t)
        {
            ps2_mic::Ps2MicMeter meter;
            const ps2_mic::Ps2MicMeter::Clock::time_point start{};
            const std::array<int16_t, 2> quiet{10, -20};
            const std::array<int16_t, 2> loud{16384, -100};

            t.IsTrue(!meter.onCaptured(quiet.data(), quiet.size(), start).has_value(), "first block opens the window");
            meter.onRead(4u);
            meter.onRead(0u);
            const auto report = meter.onCaptured(loud.data(), loud.size(), start + std::chrono::seconds(1));
            t.IsTrue(report.has_value(), "a second later it reports");
            t.Equals(*report, std::string("[mic] captured=4 samples peak=50% game_reads=2 game_bytes=4"), "report line");
            t.IsTrue(!meter.onCaptured(quiet.data(), quiet.size(), start + std::chrono::milliseconds(1500)).has_value(),
                     "counters restart with the next window");
        });

        tc.Run("file source delivers samples at the capture rate and loops", [](TestCase &t)
        {
            ps2_mic::Ps2MicFileSource source(std::vector<int16_t>{1, 2, 3});
            const ps2_mic::Ps2MicFileSource::Clock::time_point start{};
            source.restart(8000u, start);

            t.IsTrue(source.due(start).empty(), "nothing has arrived yet");
            const std::vector<int16_t> first = source.due(start + std::chrono::microseconds(250));
            t.IsTrue(first == std::vector<int16_t>({1, 2}), "250 us at 8 kHz are two samples");
            const std::vector<int16_t> next = source.due(start + std::chrono::microseconds(625));
            t.IsTrue(next == std::vector<int16_t>({3, 1, 2}), "continues where it stopped and loops");
        });

        tc.Run("a headless mic fed by a file records its samples", [](TestCase &t)
        {
            ps2_mic::Ps2MicDevice dev(false, 1.0f);
            dev.useFileSource(ps2_mic::Ps2MicFileSource(std::vector<int16_t>{700}));
            t.IsTrue(dev.open(8000u, 1u, 16u), "open succeeds");
            dev.setRecording(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            std::array<int16_t, 8> out{};
            t.Equals(dev.readRecording(reinterpret_cast<uint8_t *>(out.data()), 16u), 16u, "5 ms are over 8 samples");
            t.Equals(static_cast<int32_t>(out[7]), 700, "samples come from the file");
            dev.close();
        });

        tc.Run("talk banner shows only while the button is down with the mic open", [](TestCase &t)
        {
            ps2_mic::Ps2TalkIndicator indicator;
            indicator.talkHeld = true;
            t.IsTrue(!ps2_mic::talkBanner(indicator).has_value(), "voice off: no banner");
            indicator.micOpen = true;
            t.Equals(ps2_mic::talkBanner(indicator)->text, std::string("MIC: aguarde"), "game not recording yet");
            indicator.recording = true;
            indicator.levelPercent = 42;
            t.Equals(ps2_mic::talkBanner(indicator)->text, std::string("MIC: FALE"), "recording");
            t.Equals(ps2_mic::talkBanner(indicator)->levelPercent, 42, "level follows the voice");
            indicator.talkHeld = false;
            t.IsTrue(!ps2_mic::talkBanner(indicator).has_value(), "released: banner goes away");
        });

        tc.Run("mic device reports open, recording and level to the indicator", [](TestCase &t)
        {
            ps2_mic::Ps2TalkIndicator &indicator = ps2_mic::sharedTalkIndicator();
            ps2_mic::Ps2MicDevice dev(false, 1.0f);
            dev.useFileSource(ps2_mic::Ps2MicFileSource(std::vector<int16_t>{16384}));
            dev.open(8000u, 1u, 16u);
            dev.setRecording(true);
            t.IsTrue(indicator.micOpen.load() && indicator.recording.load(), "open and recording");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            (void)dev.availableRecordingBytes();
            t.Equals(indicator.levelPercent.load(), 50, "peak of the last block");
            dev.close();
            t.IsTrue(!indicator.micOpen.load() && !indicator.recording.load(), "closed");
        });
    });
}
