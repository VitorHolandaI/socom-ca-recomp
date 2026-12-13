#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gshdtex
{
    std::string formatKeyFilename(uint64_t key);
    std::optional<uint64_t> parseKeyFromFilename(const std::string &filename);

    class GsHdTextureManager
    {
    public:
        GsHdTextureManager() = default;
        ~GsHdTextureManager();

        GsHdTextureManager(const GsHdTextureManager &) = delete;
        GsHdTextureManager &operator=(const GsHdTextureManager &) = delete;

        void initFromEnv();
        void init(const std::string &dumpDir, const std::string &replaceDir);
        void shutdown();
        void flush();

        bool dumpingEnabled() const noexcept { return !m_dumpDir.empty(); }
        size_t indexedCount() const noexcept { return m_replaceIndex.size(); }
        bool hasReplacement(uint64_t key) const;

        void dumpRgba(uint64_t key, uint16_t width, uint16_t height, const uint32_t *rgba);
        bool loadReplacementRgba(uint64_t key, uint32_t &outW, uint32_t &outH, std::vector<uint8_t> &outRgba) const;

    private:
        struct DumpJob
        {
            uint64_t key = 0;
            uint16_t width = 0;
            uint16_t height = 0;
            std::vector<uint8_t> rgba;
        };

        void writerLoop();
        void indexReplaceDir();

        std::string m_dumpDir;
        std::string m_replaceDir;
        std::unordered_map<uint64_t, std::string> m_replaceIndex;
        std::unordered_set<uint64_t> m_dumpedKeys;

        mutable std::mutex m_mutex;
        std::condition_variable m_cv;
        std::condition_variable m_idleCv;
        std::deque<DumpJob> m_queue;
        bool m_stop = false;
        bool m_writing = false;
        std::thread m_writerThread;
    };
}
