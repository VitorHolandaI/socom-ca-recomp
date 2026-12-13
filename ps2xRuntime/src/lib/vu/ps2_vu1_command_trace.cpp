#include "runtime/ps2_vu1_command_trace.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <x86intrin.h>

namespace
{
    // List value for the skinning tail; command numbers stop well below it.
    constexpr uint8_t kSkinMark = 0xFFu;

    bool isClipCommand(uint32_t command)
    {
        return command == 2u || command == 4u || command == 6u || command == 78u || command == 106u;
    }

    vu1cmd::BatchKind widen(vu1cmd::BatchKind kind, uint32_t command)
    {
        using vu1cmd::BatchKind;
        if (command == 80u || kind == BatchKind::Skinned)
            return BatchKind::Skinned;
        if (isClipCommand(command) || kind == BatchKind::Clipped)
            return BatchKind::Clipped;
        return BatchKind::Static;
    }

    // Only the VU1 worker thread reaches this.
    vu1cmd::CommandProfile &liveProfile()
    {
        static vu1cmd::CommandProfile profile;
        return profile;
    }
}

namespace vu1cmd
{
    void CommandProfile::closeCommand(uint64_t now)
    {
        if (m_command < kCommandCount)
            m_opTicks[m_command] += now - m_commandStart;
        m_command = kCommandCount;
    }

    void CommandProfile::appendToList(uint8_t stored)
    {
        if (m_listLength < kListCapacity)
            m_list[m_listLength++] = stored;
    }

    void CommandProfile::seePc(uint32_t pc, uint64_t now)
    {
        if (!m_inProgram)
        {
            m_inProgram = true;
            m_programStart = now;
            m_kind = BatchKind::NoCommand;
            m_lastPc = 0xFFFFFFFFu;
            m_list = {};
            m_listLength = 0u;
        }
        const bool repeated = pc == m_lastPc;
        m_lastPc = pc;
        if (!repeated && pc == kSkinTail)
        {
            m_kind = BatchKind::Skinned;
            appendToList(kSkinMark);
        }
        const uint32_t offset = pc - kTableStart;
        // Table entries are 16 bytes apart: the branch and its delay slot.
        if (repeated || offset >= kCommandCount * 8u || offset % 16u != 0u)
            return;
        closeCommand(now);
        m_command = offset / 8u;
        m_commandStart = now;
        ++m_opCalls[m_command];
        appendToList(static_cast<uint8_t>(m_command + 1u));
        m_kind = widen(m_kind, m_command);
    }

    void CommandProfile::endProgram(uint64_t now)
    {
        if (!m_inProgram)
            return;
        closeCommand(now);
        m_kindTicks[static_cast<size_t>(m_kind)] += now - m_programStart;
        ++m_kindPrograms[static_cast<size_t>(m_kind)];
        ++m_programs;
        ListCost &cost = m_lists[m_list];
        cost.ticks += now - m_programStart;
        ++cost.programs;
        m_inProgram = false;
    }

    std::string CommandProfile::report() const
    {
        uint64_t total = 0u;
        for (const uint64_t ticks : m_kindTicks)
            total += ticks;
        const double scale = total == 0u ? 0.0 : 100.0 / static_cast<double>(total);
        char field[48];
        const auto append = [&](std::string &line, const char *name, uint64_t ticks, uint64_t calls)
        {
            std::snprintf(field, sizeof(field), " %s=%.1f%%/%llu", name, ticks * scale,
                          static_cast<unsigned long long>(calls));
            line += field;
        };
        std::string line = "kinds:";
        static constexpr const char *kNames[4] = {"static", "clipped", "skinned", "none"};
        for (size_t kind = 0u; kind < 4u; ++kind)
            append(line, kNames[kind], m_kindTicks[kind], m_kindPrograms[kind]);
        line += " | ops:";
        for (uint32_t command = 0u; command < kCommandCount; ++command)
        {
            if (m_opCalls[command] != 0u)
                append(line, ("op" + std::to_string(command)).c_str(), m_opTicks[command], m_opCalls[command]);
        }
        return line;
    }

    std::string CommandProfile::reportLists(size_t amount) const
    {
        uint64_t total = 0u;
        std::vector<std::pair<uint64_t, const std::pair<const CommandList, ListCost> *>> ranked;
        for (const auto &entry : m_lists)
        {
            total += entry.second.ticks;
            ranked.emplace_back(entry.second.ticks, &entry);
        }
        std::stable_sort(ranked.begin(), ranked.end(),
                         [](const auto &a, const auto &b) { return a.first > b.first; });
        std::string line;
        char field[48];
        for (size_t at = 0u; at < ranked.size() && at < amount; ++at)
        {
            std::string commands;
            for (const uint8_t stored : ranked[at].second->first)
            {
                if (stored == 0u)
                    continue;
                commands += commands.empty() ? "" : " ";
                commands += stored == kSkinMark ? std::string("pele") : std::to_string(stored - 1u);
            }
            const ListCost &cost = ranked[at].second->second;
            std::snprintf(field, sizeof(field), "]=%.1f%%/%llu", total == 0u ? 0.0 : 100.0 * cost.ticks / total,
                          static_cast<unsigned long long>(cost.programs));
            line += (line.empty() ? "[" : "; [") + commands + field;
        }
        return line;
    }

    bool active()
    {
        static const bool enabled = std::getenv("PS2X_VU1_TRACE_COMMANDS") != nullptr;
        return enabled;
    }

    void seePc(uint32_t pc)
    {
        liveProfile().seePc(pc, __rdtsc());
    }

    void endProgram()
    {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point nextReport = Clock::now();
        CommandProfile &profile = liveProfile();
        profile.endProgram(__rdtsc());
        // The game exits through _Exit, so the totals are printed as they grow.
        if (profile.programs() % 1024u != 0u || Clock::now() < nextReport)
            return;
        nextReport = Clock::now() + std::chrono::seconds(5);
        std::fprintf(stderr, "[vu1-cmd] %s\n", profile.report().c_str());
        std::fprintf(stderr, "[vu1-cmd-lists] %s\n", profile.reportLists(14u).c_str());
    }
}
