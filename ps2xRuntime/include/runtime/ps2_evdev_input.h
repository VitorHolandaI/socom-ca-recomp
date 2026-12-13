#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace ps2_evdev
{
    // Raylib/XWayland does not deliver keyboard events in this session;
    // read the evdev devices directly (the user is in the `input` group).
    class EvdevInput
    {
    public:
        // A device plugged while the game runs is opened within this time.
        static constexpr double kRescanSec = 2.0;

        // Empty `directory` reads nothing; `onlyDevice` limits input to one
        // node (a virtual test mouse) and throws if it cannot be opened.
        explicit EvdevInput(std::string directory = "/dev/input", std::string onlyDevice = {},
                            bool traceDevices = false);
        ~EvdevInput();
        EvdevInput(const EvdevInput &) = delete;
        EvdevInput &operator=(const EvdevInput &) = delete;

        // Rescans the directory every kRescanSec, then drains every device.
        void poll(double nowSec);
        bool down(int code) const;
        void clear();
        // Mouse motion accumulated since the last call (evdev REL_X/REL_Y).
        void takeMouseDelta(int32_t &dx, int32_t &dy);
        int32_t takeWheelDelta();
        // True once any device sent motion or wheel: evdev owns the mouse.
        bool sawPointerEvents() const;
        size_t deviceCount() const;

    private:
        static constexpr size_t kKeyCount = 0x300u; // KEY_CNT in linux/input.h

        struct Node
        {
            int fd = -1;
            // The kernel sends each detent as REL_WHEEL and REL_WHEEL_HI_RES;
            // a node that sent hi-res is counted by hi-res only.
            bool hiResWheel = false;
        };
        using NodeMap = std::map<std::string, Node>; // path -> device

        void rescanLocked();
        void openNodeLocked(const std::string &path);
        void dropNodeLocked(NodeMap::iterator node);
        // False when the device is gone (ENODEV) and must be dropped.
        bool drainLocked(Node &node);
        void applyRelativeLocked(Node &node, uint16_t code, int32_t value);

        std::string m_directory;
        std::string m_onlyDevice;
        bool m_traceDevices = false;
        NodeMap m_nodes;
        double m_nextRescanSec = 0.0;
        bool m_scanned = false;
        bool m_sawPointerEvents = false;
        int32_t m_relX = 0;
        int32_t m_relY = 0;
        int32_t m_relWheel = 0;
        int32_t m_relWheelHiRes = 0;
        std::array<uint8_t, (kKeyCount + 7u) / 8u> m_state{};
        mutable std::mutex m_mutex;
    };
}
