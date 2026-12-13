#include "MiniTest.h"
#include "runtime/ps2_evdev_input.h"

#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <linux/input.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
    // A FIFO named like an event node, standing in for /dev/input/eventN.
    class FakeEventNode
    {
    public:
        FakeEventNode(const std::string &directory, const std::string &name)
            : m_path(directory + "/" + name)
        {
            if (::mkfifo(m_path.c_str(), 0600) != 0)
                throw std::runtime_error("mkfifo falhou em '" + m_path + "', esperado diretorio gravavel");
            m_fd = ::open(m_path.c_str(), O_RDWR | O_NONBLOCK);
        }

        ~FakeEventNode()
        {
            unplug();
        }

        void send(uint16_t type, uint16_t code, int32_t value) const
        {
            input_event event{};
            event.type = type;
            event.code = code;
            event.value = value;
            if (::write(m_fd, &event, sizeof(event)) != static_cast<ssize_t>(sizeof(event)))
                throw std::runtime_error("write curto em '" + m_path + "', esperado um input_event inteiro");
        }

        void unplug()
        {
            if (m_fd < 0)
                return;
            ::close(m_fd);
            ::unlink(m_path.c_str());
            m_fd = -1;
        }

    private:
        std::string m_path;
        int m_fd = -1;
    };

    std::string makeInputDirectory()
    {
        char pattern[] = "/tmp/ps2x_evdev_XXXXXX";
        const char *created = ::mkdtemp(pattern);
        if (created == nullptr)
            throw std::runtime_error("mkdtemp falhou para '/tmp/ps2x_evdev_XXXXXX', esperado /tmp gravavel");
        return created;
    }
}

void register_ps2_evdev_input_tests()
{
    MiniTest::Case("PS2EvdevInput", [](TestCase &tc)
    {
        tc.Run("reads relative motion, wheel and keys from an event node", [](TestCase &t)
        {
            const std::string directory = makeInputDirectory();
            FakeEventNode mouse(directory, "event0");
            ps2_evdev::EvdevInput input(directory);
            t.IsTrue(!input.sawPointerEvents(), "no motion before the first event");
            mouse.send(EV_REL, REL_X, 7);
            mouse.send(EV_REL, REL_Y, -3);
            mouse.send(EV_REL, REL_X, 5);
            mouse.send(EV_REL, REL_WHEEL, -1);
            mouse.send(EV_KEY, BTN_LEFT, 1);
            input.poll(0.0);
            int32_t dx = 0;
            int32_t dy = 0;
            input.takeMouseDelta(dx, dy);
            t.IsTrue(dx == 12 && dy == -3, "motion accumulates across events");
            t.IsTrue(input.takeWheelDelta() == -1, "wheel notch is reported");
            t.IsTrue(input.down(BTN_LEFT), "button is held");
            t.IsTrue(input.sawPointerEvents(), "the node counts as a motion source");
            input.takeMouseDelta(dx, dy);
            t.IsTrue(dx == 0 && dy == 0, "taking clears the delta");
            mouse.unplug();
            ::rmdir(directory.c_str());
        });

        tc.Run("a wheel detent sent in both resolutions counts once", [](TestCase &t)
        {
            const std::string directory = makeInputDirectory();
            FakeEventNode mouse(directory, "event0");
            ps2_evdev::EvdevInput input(directory);
            for (int detent = 0; detent < 2; ++detent)
            {
                mouse.send(EV_REL, REL_WHEEL_HI_RES, 120);
                mouse.send(EV_REL, REL_WHEEL, 1);
            }
            input.poll(0.0);
            t.IsTrue(input.takeWheelDelta() == 2, "two detents, not four");
            mouse.unplug();
            ::rmdir(directory.c_str());
        });

        tc.Run("a mouse plugged after start is opened on the next rescan", [](TestCase &t)
        {
            const std::string directory = makeInputDirectory();
            FakeEventNode keyboard(directory, "event0");
            ps2_evdev::EvdevInput input(directory);
            input.poll(10.0);
            t.IsTrue(input.deviceCount() == 1u, "starts with the keyboard only");

            FakeEventNode mouse(directory, "event1");
            mouse.send(EV_REL, REL_X, 9);
            input.poll(10.0 + ps2_evdev::EvdevInput::kRescanSec * 0.5);
            t.IsTrue(input.deviceCount() == 1u, "no directory scan before the interval");
            input.poll(10.0 + ps2_evdev::EvdevInput::kRescanSec + 0.1);
            int32_t dx = 0;
            int32_t dy = 0;
            input.takeMouseDelta(dx, dy);
            t.IsTrue(input.deviceCount() == 2u, "the new node is opened");
            t.IsTrue(dx == 9, "its motion is delivered");
            mouse.unplug();
            keyboard.unplug();
            ::rmdir(directory.c_str());
        });

        tc.Run("an unplugged node is dropped and its keys are released", [](TestCase &t)
        {
            const std::string directory = makeInputDirectory();
            FakeEventNode mouse(directory, "event3");
            ps2_evdev::EvdevInput input(directory);
            mouse.send(EV_KEY, BTN_RIGHT, 1);
            input.poll(0.0);
            t.IsTrue(input.down(BTN_RIGHT), "button held before the unplug");
            mouse.unplug();
            input.poll(ps2_evdev::EvdevInput::kRescanSec + 0.1);
            t.IsTrue(input.deviceCount() == 0u, "the vanished node is closed");
            t.IsTrue(!input.down(BTN_RIGHT), "no key stays stuck");
            ::rmdir(directory.c_str());
        });

        tc.Run("only event nodes are opened", [](TestCase &t)
        {
            const std::string directory = makeInputDirectory();
            FakeEventNode legacy(directory, "mouse0");
            FakeEventNode node(directory, "event12");
            ps2_evdev::EvdevInput input(directory);
            t.IsTrue(input.deviceCount() == 1u, "mouse0 is not an evdev node");
            legacy.unplug();
            node.unplug();
            ::rmdir(directory.c_str());
        });

        tc.Run("a single device path limits input to that node", [](TestCase &t)
        {
            const std::string directory = makeInputDirectory();
            FakeEventNode real(directory, "event0");
            FakeEventNode chosen(directory, "event1");
            ps2_evdev::EvdevInput input(directory, directory + "/event1");
            real.send(EV_REL, REL_X, 100);
            chosen.send(EV_REL, REL_X, 4);
            input.poll(0.0);
            int32_t dx = 0;
            int32_t dy = 0;
            input.takeMouseDelta(dx, dy);
            t.IsTrue(input.deviceCount() == 1u && dx == 4, "the other node is ignored");

            bool threw = false;
            try
            {
                ps2_evdev::EvdevInput missing(directory, directory + "/event9");
            }
            catch (const std::invalid_argument &error)
            {
                threw = std::string(error.what()).find("event9") != std::string::npos;
            }
            t.IsTrue(threw, "an unreadable path is reported by name");
            real.unplug();
            chosen.unplug();
            ::rmdir(directory.c_str());
        });
    });
}
