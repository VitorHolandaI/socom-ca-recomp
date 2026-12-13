#pragma once

#include "iop_cpu.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ps2x::iop::detail
{
    // PS2X_IOP_PROBE_PC=46e7c,47364: logs the registers each time the IOP
    // reaches one of the addresses. Reverse-engineering aid for IRX code.
    class IopPcProbe
    {
    public:
        static constexpr uint32_t kDefaultHitsPerAddress = 200u;

        explicit IopPcProbe(std::string_view list, uint32_t hitsPerAddress = kDefaultHitsPerAddress)
            : m_hitsPerAddress(hitsPerAddress)
        {
            size_t at = 0u;
            while (at < list.size())
            {
                const size_t comma = std::min(list.find(',', at), list.size());
                addAddress(trim(list.substr(at, comma - at)), list);
                at = comma + 1u;
            }
        }

        [[nodiscard]] bool enabled() const noexcept { return !m_hitsLeft.empty(); }

        // True while `pc` is watched and has hits left; counts the hit.
        [[nodiscard]] bool hit(uint32_t pc)
        {
            const auto found = m_hitsLeft.find(pc);
            if (found == m_hitsLeft.end() || found->second == 0u)
                return false;
            --found->second;
            return true;
        }

        [[nodiscard]] static std::string line(const IopCpuState &cpu, int threadId)
        {
            char text[160];
            std::snprintf(text, sizeof(text),
                          "[iop-probe] pc=%05X th=%d v0=%08X a0=%08X a1=%08X a2=%08X a3=%08X ra=%05X",
                          cpu.pc, threadId, cpu.gpr[2], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7],
                          cpu.gpr[31]);
            return text;
        }

    private:
        static std::string_view trim(std::string_view text)
        {
            while (!text.empty() && text.front() == ' ')
                text.remove_prefix(1u);
            while (!text.empty() && text.back() == ' ')
                text.remove_suffix(1u);
            return text;
        }

        void addAddress(std::string_view item, std::string_view list)
        {
            if (item.empty())
                return;
            const std::string text(item);
            size_t used = 0u;
            unsigned long value = 0u;
            try
            {
                value = std::stoul(text, &used, 16);
            }
            catch (const std::exception &)
            {
                used = 0u;
            }
            if (used != text.size())
                throw std::invalid_argument("PS2X_IOP_PROBE_PC invalido: '" + text + "' em '" + std::string(list) +
                                            "', esperado enderecos hex separados por virgula (ex.: 46e7c,47364)");
            m_hitsLeft[static_cast<uint32_t>(value)] = m_hitsPerAddress;
        }

        uint32_t m_hitsPerAddress;
        std::unordered_map<uint32_t, uint32_t> m_hitsLeft;
    };
}
