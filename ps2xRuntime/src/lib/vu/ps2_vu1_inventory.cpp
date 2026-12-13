#include "ps2_vu1_inventory.h"
#include "ps2_vu1_code_hash.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace vu1inv
{
    namespace
    {
        constexpr uint64_t kDumpEveryExecutes = 3000u;
        constexpr uint32_t kLoiKey = 0x2000u;

        struct ProgKey
        {
            uint64_t hash;
            uint32_t startPC;
            bool operator<(const ProgKey &other) const
            {
                return hash != other.hash ? hash < other.hash : startPC < other.startPC;
            }
        };

        struct ProgStats
        {
            uint64_t calls = 0;
            uint64_t resumes = 0;
            uint64_t cycles = 0;
            uint64_t pairs = 0;
            uint64_t iBit = 0;
            uint64_t eBit = 0;
            uint64_t mBit = 0;
            uint64_t dBit = 0;
            uint64_t tBit = 0;
            std::map<uint32_t, uint64_t> upperOps;
            std::map<uint32_t, uint64_t> lowerOps;
        };

        // Upper key: op, or 0x100|special2 when op >= 0x3C.
        uint32_t upperKey(uint32_t upper)
        {
            const uint32_t op = upper & 0x3Fu;
            if (op < 0x3Cu)
                return op;
            return 0x100u | ((upper & 3u) | ((upper >> 4) & 0x7Cu));
        }

        // Lower key: opHi, or 0x800|funct (< 0x3C) / 0x1000|funct2 (>= 0x3C, as
        // execLower decodes it) for the 0x40 group.
        uint32_t lowerKey(uint32_t lower)
        {
            const uint32_t opHi = (lower >> 25) & 0x7Fu;
            if (opHi != 0x40u)
                return opHi;
            const uint32_t funct = lower & 0x3Fu;
            if (funct < 0x3Cu)
                return 0x800u | funct;
            return 0x1000u | ((lower & 3u) | ((lower >> 4) & 0x7Cu));
        }

        std::string hex(uint64_t value, int width)
        {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%0*llx", width,
                          static_cast<unsigned long long>(value));
            return buffer;
        }

        class Inventory
        {
        public:
            ~Inventory() { dump(); }

            void execute(const void *interp, const uint8_t *code, uint32_t size,
                         uint32_t startPC)
            {
                ++enter(interp, code, size, startPC).calls;
                if (++m_executes % kDumpEveryExecutes == 0u)
                    dump();
            }

            void resume(const void *interp, const uint8_t *code, uint32_t size,
                        uint32_t pc)
            {
                ++enter(interp, code, size, pc).resumes;
            }

            void pair(const void *interp, const PairInfo &info)
            {
                const auto it = m_current.find(interp);
                if (it == m_current.end())
                    return;
                ProgStats &stats = m_stats[it->second];
                ++stats.pairs;
                stats.iBit += info.iBit ? 1u : 0u;
                stats.eBit += info.eBit ? 1u : 0u;
                stats.mBit += info.mBit ? 1u : 0u;
                stats.dBit += info.dBit ? 1u : 0u;
                stats.tBit += info.tBit ? 1u : 0u;
                ++stats.upperOps[upperKey(info.upper)];
                // With the I bit the lower word is a float immediate (LOI).
                ++stats.lowerOps[info.iBit ? kLoiKey : lowerKey(info.lower)];
            }

            void leave(const void *interp, uint64_t cycles)
            {
                const auto it = m_current.find(interp);
                if (it != m_current.end())
                    m_stats[it->second].cycles += cycles;
            }

        private:
            ProgStats &enter(const void *interp, const uint8_t *code, uint32_t size,
                             uint32_t pc)
            {
                const uint64_t hash = vu1CodeHash(code, size);
                if (m_blobsSeen.insert(hash).second)
                    writeBlob(hash, code, size);
                m_current[interp] = ProgKey{hash, pc};
                return m_stats[m_current[interp]];
            }

            static std::string outputDir()
            {
                const char *raw = std::getenv("PS2X_VU1_PROGS_DIR");
                return raw != nullptr && *raw != '\0' ? raw : "/tmp/vu1_progs";
            }

            static void writeBlob(uint64_t hash, const uint8_t *code, uint32_t size)
            {
                const std::string path = outputDir() + "/" + hex(hash, 16) + ".bin";
                std::ofstream out(path, std::ios::binary);
                if (!out)
                {
                    std::fprintf(stderr,
                                 "[vu1-inv] cannot write '%s' (create the directory first)\n",
                                 path.c_str());
                    return;
                }
                out.write(reinterpret_cast<const char *>(code), size);
            }

            static void writeOps(std::ofstream &out, const std::map<uint32_t, uint64_t> &ops)
            {
                bool first = true;
                for (const auto &[key, count] : ops)
                {
                    out << (first ? "" : ",") << "\"" << hex(key, 3) << "\":" << count;
                    first = false;
                }
            }

            void dump() const
            {
                const std::string path = outputDir() + "/inventory.json";
                std::ofstream out(path);
                if (!out)
                {
                    std::fprintf(stderr, "[vu1-inv] cannot write '%s'\n", path.c_str());
                    return;
                }
                out << "[\n";
                bool first = true;
                for (const auto &[key, stats] : m_stats)
                {
                    out << (first ? "" : ",\n") << "{\"hash\":\"" << hex(key.hash, 16)
                        << "\",\"startPC\":" << key.startPC << ",\"calls\":" << stats.calls
                        << ",\"resumes\":" << stats.resumes << ",\"cycles\":" << stats.cycles
                        << ",\"pairs\":" << stats.pairs << ",\"iBit\":" << stats.iBit
                        << ",\"eBit\":" << stats.eBit << ",\"mBit\":" << stats.mBit
                        << ",\"dBit\":" << stats.dBit << ",\"tBit\":" << stats.tBit
                        << ",\"upper\":{";
                    writeOps(out, stats.upperOps);
                    out << "},\"lower\":{";
                    writeOps(out, stats.lowerOps);
                    out << "}}";
                    first = false;
                }
                out << "\n]\n";
            }

            std::map<ProgKey, ProgStats> m_stats;
            std::unordered_map<const void *, ProgKey> m_current;
            std::unordered_set<uint64_t> m_blobsSeen;
            uint64_t m_executes = 0;
        };

        Inventory &inventory()
        {
            static Inventory instance;
            return instance;
        }
    }

    bool enabled()
    {
        static const bool value = std::getenv("PS2X_VU1_DUMP_PROGS") != nullptr;
        return value;
    }

    bool enabledVu0()
    {
        static const bool value = std::getenv("PS2X_VU0_DUMP_PROGS") != nullptr;
        return value;
    }

    void onExecute(const void *interp, const uint8_t *code, uint32_t codeSize, uint32_t startPC)
    {
        inventory().execute(interp, code, codeSize, startPC);
    }

    void onResume(const void *interp, const uint8_t *code, uint32_t codeSize, uint32_t pc)
    {
        inventory().resume(interp, code, codeSize, pc);
    }

    void onPair(const void *interp, const PairInfo &pair) { inventory().pair(interp, pair); }

    void onLeave(const void *interp, uint64_t cycles) { inventory().leave(interp, cycles); }
}
