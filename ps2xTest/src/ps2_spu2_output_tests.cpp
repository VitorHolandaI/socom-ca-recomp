#include "MiniTest.h"
#include "runtime/ps2_spu2_output.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    // `count` stereo frames whose left sample counts up from `first`.
    std::vector<int16_t> countingFrames(size_t count, int16_t first)
    {
        std::vector<int16_t> frames(count * 2u);
        for (size_t i = 0u; i < count; ++i)
        {
            frames[i * 2u] = static_cast<int16_t>(first + static_cast<int16_t>(i));
            frames[i * 2u + 1u] = static_cast<int16_t>(-frames[i * 2u]);
        }
        return frames;
    }

    std::vector<uint8_t> readFile(const std::filesystem::path &path)
    {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }

    uint32_t read32(const std::vector<uint8_t> &bytes, size_t offset)
    {
        uint32_t value = 0u;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    }

    std::filesystem::path scratchWav(const char *name)
    {
        return std::filesystem::temp_directory_path() / (std::string("ps2x_spu2_output_") + name + ".wav");
    }
}

void register_ps2_spu2_output_tests()
{
    MiniTest::Case("PS2Spu2Output", [](TestCase &tc)
    {
        tc.Run("nobody listens until a device plays or a dump records", [](TestCase &t)
        {
            Spu2FrameOutput output;
            t.IsFalse(output.listening(), "silent by default");
            const std::vector<int16_t> frames = countingFrames(64u, 1);
            output.submitFrames(frames.data(), 64u);
            t.Equals(output.queuedFrames(), static_cast<size_t>(0u), "nothing is queued for a closed device");
            output.setDevicePlaying(true);
            t.IsTrue(output.listening(), "device playing");
        });

        tc.Run("the queue hands frames over in order once it has a cushion", [](TestCase &t)
        {
            Spu2FrameOutput output;
            output.setDevicePlaying(true);
            std::vector<int16_t> pulled(512u * 2u, 77);
            const std::vector<int16_t> small = countingFrames(100u, 1);
            output.submitFrames(small.data(), 100u);
            t.Equals(output.pullFrames(pulled.data(), 512u), static_cast<size_t>(0u), "below the cushion: silence");
            t.Equals(static_cast<int>(pulled[0]), 0, "silence written");

            const std::vector<int16_t> rest = countingFrames(Spu2FrameOutput::kPrimeFrames, 101);
            output.submitFrames(rest.data(), Spu2FrameOutput::kPrimeFrames);
            t.Equals(output.pullFrames(pulled.data(), 512u), static_cast<size_t>(512u), "now it plays");
            t.Equals(static_cast<int>(pulled[0]), 1, "oldest frame first");
            bool rising = true;
            for (size_t i = 1u; i < 512u; ++i)
                rising = rising && pulled[i * 2u] >= pulled[(i - 1u) * 2u] && pulled[i * 2u + 1u] == -pulled[i * 2u];
            t.IsTrue(rising, "in order, both channels together");
            t.IsTrue(pulled[2u * 511u] >= 512 && pulled[2u * 511u] <= 518, "at about one frame a frame");
            const size_t left = output.queuedFrames();
            t.IsTrue(left <= Spu2FrameOutput::kPrimeFrames + 100u - 512u && left + 8u >= Spu2FrameOutput::kPrimeFrames + 100u - 512u,
                     "the rest waits");
        });

        tc.Run("running dry pads with silence and waits for a cushion again", [](TestCase &t)
        {
            Spu2FrameOutput output;
            output.setDevicePlaying(true);
            const std::vector<int16_t> frames = countingFrames(Spu2FrameOutput::kPrimeFrames, 1);
            output.submitFrames(frames.data(), Spu2FrameOutput::kPrimeFrames);
            const size_t asked = Spu2FrameOutput::kPrimeFrames + 10u;
            std::vector<int16_t> pulled(asked * 2u, 77);
            const size_t taken = output.pullFrames(pulled.data(), asked);
            // The last queued frame has no successor to interpolate with.
            t.Equals(taken, Spu2FrameOutput::kPrimeFrames - 1u, "all that could be played");
            t.Equals(static_cast<int>(pulled[(asked - 1u) * 2u]), 0, "then silence");
            t.Equals(output.silentFrames(), static_cast<uint64_t>(11u), "underrun counted");
            output.submitFrames(frames.data(), 10u);
            t.Equals(output.pullFrames(pulled.data(), 10u), static_cast<size_t>(0u), "waits for the cushion");
        });

        tc.Run("an emulator ahead of the device loses the oldest frames", [](TestCase &t)
        {
            Spu2FrameOutput output;
            output.setDevicePlaying(true);
            const size_t capacity = Spu2FrameOutput::kCapacityFrames;
            const std::vector<int16_t> first = countingFrames(capacity, 0);
            output.submitFrames(first.data(), capacity);
            const std::vector<int16_t> more = countingFrames(300u, 20000);
            output.submitFrames(more.data(), 300u);
            t.Equals(output.queuedFrames(), capacity, "never above the capacity");
            t.Equals(output.droppedFrames(), static_cast<uint64_t>(300u), "300 frames dropped");
            std::vector<int16_t> pulled(1000u * 2u);
            t.Equals(output.pullFrames(pulled.data(), 1000u), static_cast<size_t>(1000u), "plays from what is left");
            t.Equals(static_cast<int>(pulled[0]), 300, "the oldest 300 are gone");
        });

        tc.Run("a clock 0.5% off either way is absorbed with no drop and no gap", [](TestCase &t)
        {
            for (const double speed : {1.005, 0.995})
            {
                Spu2FrameOutput output;
                output.setDevicePlaying(true);
                const std::vector<int16_t> burst = countingFrames(1024u, 0);
                std::vector<int16_t> pulled(512u * 2u);
                double owed = 0.0;
                uint64_t silentWhilePriming = 0u;
                // 30 s of 512-frame device callbacks against a producer at `speed`.
                for (uint32_t callback = 0u; callback < 2800u; ++callback)
                {
                    owed += 512.0 * speed;
                    const size_t produced = static_cast<size_t>(owed);
                    owed -= static_cast<double>(produced);
                    output.submitFrames(burst.data(), produced);
                    (void)output.pullFrames(pulled.data(), 512u);
                    if (callback == 20u)
                        silentWhilePriming = output.silentFrames();
                }
                t.Equals(output.droppedFrames(), static_cast<uint64_t>(0u), "nothing dropped");
                t.Equals(output.silentFrames(), silentWhilePriming, "no gap after the first cushion");
                const size_t queued = output.queuedFrames();
                t.IsTrue(queued > 600u && queued < 6000u, "the queue settles between empty and full");
            }
        });

        tc.Run("WAV dump: header and samples, stops at the limit", [](TestCase &t)
        {
            const std::filesystem::path path = scratchWav("dump");
            Spu2FrameOutput output;
            output.startWavDump(path.string(), 1u);
            t.IsTrue(output.listening(), "a dump listens without a device");
            const std::vector<int16_t> frames = countingFrames(30000u, 5);
            output.submitFrames(frames.data(), 30000u);
            t.IsTrue(output.listening(), "still inside the second");
            output.submitFrames(frames.data(), 30000u);
            t.IsFalse(output.listening(), "full: nobody listens any more");

            const std::vector<uint8_t> wav = readFile(path);
            t.Equals(wav.size(), static_cast<size_t>(44u + 48000u * 4u), "one second of stereo 16-bit");
            t.Equals(std::memcmp(wav.data(), "RIFF", 4u), 0, "RIFF");
            t.Equals(std::memcmp(wav.data() + 8u, "WAVEfmt ", 8u), 0, "WAVE fmt");
            t.Equals(read32(wav, 4u), 36u + 48000u * 4u, "RIFF size");
            t.Equals(read32(wav, 24u), 48000u, "sample rate");
            t.Equals(read32(wav, 40u), 48000u * 4u, "data size");
            int16_t left = 0;
            std::memcpy(&left, wav.data() + 44u + 4u * 100u, sizeof(left));
            t.Equals(static_cast<int>(left), 105, "samples as submitted");
            std::filesystem::remove(path);
        });

        tc.Run("WAV dump: bad path and bad seconds say what was wrong", [](TestCase &t)
        {
            Spu2FrameOutput output;
            std::string message;
            try
            {
                output.startWavDump("/nonexistent_ps2x_dir/out.wav", 1u);
            }
            catch (const std::runtime_error &error)
            {
                message = error.what();
            }
            t.IsTrue(message.find("/nonexistent_ps2x_dir/out.wav") != std::string::npos, "names the path");
            t.IsFalse(output.listening(), "no dump started");

            t.Equals(Spu2WavDump::parseSeconds(nullptr), Spu2WavDump::kDefaultSeconds, "default");
            t.Equals(Spu2WavDump::parseSeconds("15"), 15u, "plain number");
            message.clear();
            try
            {
                (void)Spu2WavDump::parseSeconds("12s");
            }
            catch (const std::invalid_argument &error)
            {
                message = error.what();
            }
            t.IsTrue(message.find("'12s'") != std::string::npos, "names the value");
        });
    });
}
