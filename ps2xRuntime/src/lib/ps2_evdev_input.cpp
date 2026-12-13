#include "runtime/ps2_evdev_input.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <set>
#include <stdexcept>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>

namespace ps2_evdev
{
    namespace
    {
        constexpr int32_t kWheelHiResPerNotch = 120;

        void traceOpenedNode(const std::string &path, int fd)
        {
            char name[128] = "?";
            unsigned char relBits[(REL_CNT + 7) / 8]{};
            ::ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
            ::ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relBits)), relBits);
            const bool pointer = (relBits[0] & ((1u << REL_X) | (1u << REL_Y))) != 0u;
            std::fprintf(stderr, "[mouse] evdev abriu %s '%s' rel_xy=%d\n", path.c_str(), name, pointer ? 1 : 0);
        }
    }

    EvdevInput::EvdevInput(std::string directory, std::string onlyDevice, bool traceDevices)
        : m_directory(std::move(directory)), m_onlyDevice(std::move(onlyDevice)), m_traceDevices(traceDevices)
    {
        static_assert(kKeyCount == KEY_CNT, "kKeyCount must follow linux/input.h");
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_onlyDevice.empty())
        {
            rescanLocked();
            return;
        }
        openNodeLocked(m_onlyDevice);
        if (m_nodes.empty())
            throw std::invalid_argument("PS2X_EVDEV_DEVICE invalido: '" + m_onlyDevice + "' (" +
                                        std::strerror(errno) + "), esperado /dev/input/eventN legivel");
    }

    EvdevInput::~EvdevInput()
    {
        for (const auto &[path, node] : m_nodes)
            ::close(node.fd);
    }

    void EvdevInput::openNodeLocked(const std::string &path)
    {
        const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            return;
        m_nodes.emplace(path, Node{fd, false});
        if (m_traceDevices)
            traceOpenedNode(path, fd);
    }

    void EvdevInput::dropNodeLocked(NodeMap::iterator node)
    {
        if (m_traceDevices)
            std::fprintf(stderr, "[mouse] evdev perdeu %s\n", node->first.c_str());
        ::close(node->second.fd);
        m_nodes.erase(node);
        // The lost device can no longer send key-up: release everything.
        m_state.fill(0u);
    }

    void EvdevInput::rescanLocked()
    {
        if (m_directory.empty() || !m_onlyDevice.empty())
            return;
        DIR *dir = ::opendir(m_directory.c_str());
        if (dir == nullptr)
            return;
        std::set<std::string> present;
        while (const dirent *entry = ::readdir(dir))
        {
            const std::string name(entry->d_name);
            if (name.rfind("event", 0) == 0)
                present.insert(m_directory + "/" + name);
        }
        ::closedir(dir);
        for (auto node = m_nodes.begin(); node != m_nodes.end();)
        {
            const auto current = node++;
            if (present.count(current->first) == 0u)
                dropNodeLocked(current);
        }
        for (const std::string &path : present)
        {
            if (m_nodes.count(path) == 0u)
                openNodeLocked(path);
        }
    }

    void EvdevInput::applyRelativeLocked(Node &node, uint16_t code, int32_t value)
    {
        m_sawPointerEvents = true;
        if (code == REL_X || code == REL_Y)
        {
            (code == REL_X ? m_relX : m_relY) += value;
        }
        else if (code == REL_WHEEL && !node.hiResWheel)
        {
            m_relWheel += value;
        }
#ifdef REL_WHEEL_HI_RES
        else if (code == REL_WHEEL_HI_RES)
        {
            node.hiResWheel = true;
            m_relWheelHiRes += value;
            m_relWheel += m_relWheelHiRes / kWheelHiResPerNotch;
            m_relWheelHiRes %= kWheelHiResPerNotch;
        }
#endif
    }

    bool EvdevInput::drainLocked(Node &node)
    {
        input_event events[64];
        ssize_t count = 0;
        while ((count = ::read(node.fd, events, sizeof(events))) > 0)
        {
            const size_t n = static_cast<size_t>(count) / sizeof(input_event);
            for (size_t i = 0; i < n; ++i)
            {
                if (events[i].type == EV_REL)
                {
                    applyRelativeLocked(node, events[i].code, events[i].value);
                    continue;
                }
                if (events[i].type != EV_KEY || events[i].code >= KEY_CNT)
                    continue;
                const size_t byte = static_cast<size_t>(events[i].code) / 8u;
                const uint8_t bit = static_cast<uint8_t>(1u << (events[i].code % 8));
                if (events[i].value != 0)
                    m_state[byte] = static_cast<uint8_t>(m_state[byte] | bit);
                else
                    m_state[byte] = static_cast<uint8_t>(m_state[byte] & static_cast<uint8_t>(~bit));
            }
        }
        return !(count < 0 && errno == ENODEV);
    }

    void EvdevInput::poll(double nowSec)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_scanned || nowSec >= m_nextRescanSec)
        {
            if (m_scanned)
                rescanLocked();
            m_scanned = true;
            m_nextRescanSec = nowSec + kRescanSec;
        }
        for (auto node = m_nodes.begin(); node != m_nodes.end();)
        {
            const auto current = node++;
            if (!drainLocked(current->second))
                dropNodeLocked(current);
        }
    }

    bool EvdevInput::down(int code) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (code < 0 || code >= KEY_CNT)
            return false;
        return (m_state[static_cast<size_t>(code) / 8u] &
                static_cast<uint8_t>(1u << (code % 8))) != 0u;
    }

    void EvdevInput::clear()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.fill(0u);
        m_relX = 0;
        m_relY = 0;
        m_relWheel = 0;
        m_relWheelHiRes = 0;
    }

    void EvdevInput::takeMouseDelta(int32_t &dx, int32_t &dy)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        dx = m_relX;
        dy = m_relY;
        m_relX = 0;
        m_relY = 0;
    }

    int32_t EvdevInput::takeWheelDelta()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const int32_t wheel = m_relWheel;
        m_relWheel = 0;
        return wheel;
    }

    bool EvdevInput::sawPointerEvents() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_sawPointerEvents;
    }

    size_t EvdevInput::deviceCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_nodes.size();
    }
}
