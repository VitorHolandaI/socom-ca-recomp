#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>

// PS2X_VU1_TRACE_COMMANDS: where the VU1 time of SOCOM CA's microprogram
// 0c72f450579ee02c goes, per command of its jump table and per batch kind.
namespace vu1cmd
{
    inline constexpr uint32_t kTableStart = 0x1798u; // command N jumps to start + 8N
    inline constexpr uint32_t kCommandCount = 126u;

    // After the last bone batch the posed vertices are copied back here and
    // drawn by an ordinary command list, without passing through op80.
    inline constexpr uint32_t kSkinTail = 0x3560u;

    // Longer lists are cut here; enough to tell the batch types apart.
    inline constexpr uint32_t kListCapacity = 24u;

    // Skinned wins over clipped: a character batch stays a character batch.
    enum class BatchKind { Static, Clipped, Skinned, NoCommand };

    class CommandProfile
    {
    public:
        // Call with every pc the dispatcher sees and a monotonic tick count.
        void seePc(uint32_t pc, uint64_t now);
        void endProgram(uint64_t now);
        [[nodiscard]] uint64_t programs() const noexcept { return m_programs; }
        // One line: "kinds: static=…%/n … | ops: op80=…%/n …", % of program time.
        [[nodiscard]] std::string report() const;
        // "[94 10 38]=12.0%/n; …": the `amount` costliest command lists.
        [[nodiscard]] std::string reportLists(size_t amount) const;

    private:
        // Command numbers plus one, zero filled, so lists compare as values.
        using CommandList = std::array<uint8_t, kListCapacity>;
        struct ListCost
        {
            uint64_t ticks = 0u;
            uint64_t programs = 0u;
        };

        void closeCommand(uint64_t now);
        void appendToList(uint8_t stored);

        std::array<uint64_t, kCommandCount> m_opTicks{};
        std::array<uint64_t, kCommandCount> m_opCalls{};
        std::array<uint64_t, 4> m_kindTicks{};
        std::array<uint64_t, 4> m_kindPrograms{};
        std::map<CommandList, ListCost> m_lists;
        CommandList m_list{};
        uint32_t m_listLength = 0u;
        uint64_t m_programStart = 0u;
        uint64_t m_commandStart = 0u;
        uint64_t m_programs = 0u;
        uint32_t m_command = kCommandCount;
        uint32_t m_lastPc = 0xFFFFFFFFu;
        BatchKind m_kind = BatchKind::NoCommand;
        bool m_inProgram = false;
    };

    bool active();
    void seePc(uint32_t pc);
    void endProgram();
}
