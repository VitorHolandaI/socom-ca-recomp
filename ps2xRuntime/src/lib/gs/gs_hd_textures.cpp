#include "runtime/gs/gs_hd_textures.h"

#include <raylib.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace gshdtex
{
    namespace
    {
        constexpr size_t kMaxQueuedDumps = 512u;

        bool isHexDigit(char c)
        {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }
    }

    std::string formatKeyFilename(uint64_t key)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%016llx.png", static_cast<unsigned long long>(key));
        return std::string(buf);
    }

    std::optional<uint64_t> parseKeyFromFilename(const std::string &filename)
    {
        if (filename.size() != 20u)
            return std::nullopt;
        const std::string ext = filename.substr(16u);
        if (ext != ".png" && ext != ".PNG")
            return std::nullopt;
        uint64_t value = 0u;
        for (size_t i = 0u; i < 16u; ++i)
        {
            const char c = filename[i];
            if (!isHexDigit(c))
                return std::nullopt;
            const char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const uint64_t nibble = (lc >= 'a') ? static_cast<uint64_t>(lc - 'a' + 10) : static_cast<uint64_t>(lc - '0');
            value = (value << 4u) | nibble;
        }
        return value;
    }

    GsHdTextureManager::~GsHdTextureManager()
    {
        shutdown();
    }

    void GsHdTextureManager::initFromEnv()
    {
        const char *dumpEnv = std::getenv("PS2X_TEX_DUMP_DIR");
        const char *replaceEnv = std::getenv("PS2X_TEX_REPLACE_DIR");
        init(dumpEnv ? dumpEnv : "", replaceEnv ? replaceEnv : "");
    }

    void GsHdTextureManager::init(const std::string &dumpDir, const std::string &replaceDir)
    {
        shutdown();
        m_dumpDir = dumpDir;
        m_replaceDir = replaceDir;
        m_replaceIndex.clear();
        m_dumpedKeys.clear();

        if (!m_dumpDir.empty())
        {
            std::error_code ec;
            fs::create_directories(m_dumpDir, ec);
            m_stop = false;
            m_writerThread = std::thread(&GsHdTextureManager::writerLoop, this);
            std::fprintf(stderr, "[gs-hd] dump dir=%s\n", m_dumpDir.c_str());
        }

        if (!m_replaceDir.empty())
        {
            indexReplaceDir();
            std::fprintf(stderr, "[gs-hd] replace dir=%s indexed=%zu\n", m_replaceDir.c_str(), m_replaceIndex.size());
        }
    }

    void GsHdTextureManager::indexReplaceDir()
    {
        std::error_code ec;
        if (!fs::exists(m_replaceDir, ec))
            return;
        for (const auto &entry : fs::recursive_directory_iterator(m_replaceDir, ec))
        {
            if (ec || !entry.is_regular_file(ec))
                continue;
            const std::string fname = entry.path().filename().string();
            if (const auto key = parseKeyFromFilename(fname))
                m_replaceIndex[*key] = entry.path().string();
        }
    }

    void GsHdTextureManager::shutdown()
    {
        if (m_writerThread.joinable())
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_stop = true;
            }
            m_cv.notify_all();
            m_writerThread.join();
        }
        m_queue.clear();
        m_stop = false;
        m_writing = false;
    }

    void GsHdTextureManager::flush()
    {
        if (!m_writerThread.joinable())
            return;
        std::unique_lock<std::mutex> lock(m_mutex);
        m_idleCv.wait(lock, [this]() { return m_queue.empty() && !m_writing; });
    }

    bool GsHdTextureManager::hasReplacement(uint64_t key) const
    {
        return m_replaceIndex.find(key) != m_replaceIndex.end();
    }

    void GsHdTextureManager::dumpRgba(uint64_t key, uint16_t width, uint16_t height, const uint32_t *rgba)
    {
        if (m_dumpDir.empty() || !rgba || width == 0u || height == 0u)
            return;
        if (!m_dumpedKeys.insert(key).second)
            return;

        const fs::path outPath = fs::path(m_dumpDir) / formatKeyFilename(key);
        std::error_code ec;
        if (fs::exists(outPath, ec))
            return;

        const size_t byteCount = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        DumpJob job{};
        job.key = key;
        job.width = width;
        job.height = height;
        job.rgba.resize(byteCount);
        std::memcpy(job.rgba.data(), rgba, byteCount);

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_queue.size() >= kMaxQueuedDumps)
                return;
            m_queue.push_back(std::move(job));
        }
        m_cv.notify_one();
    }

    void GsHdTextureManager::writerLoop()
    {
        for (;;)
        {
            DumpJob job;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait(lock, [this]() { return m_stop || !m_queue.empty(); });
                if (m_stop && m_queue.empty())
                {
                    m_writing = false;
                    m_idleCv.notify_all();
                    return;
                }
                job = std::move(m_queue.front());
                m_queue.pop_front();
                m_writing = true;
            }

            const std::string outPath = (fs::path(m_dumpDir) / formatKeyFilename(job.key)).string();
            Image img{};
            img.data = job.rgba.data();
            img.width = static_cast<int>(job.width);
            img.height = static_cast<int>(job.height);
            img.mipmaps = 1;
            img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
            ExportImage(img, outPath.c_str());

            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_writing = false;
            }
            m_idleCv.notify_all();
        }
    }

    bool GsHdTextureManager::loadReplacementRgba(uint64_t key, uint32_t &outW, uint32_t &outH,
                                                 std::vector<uint8_t> &outRgba) const
    {
        const auto it = m_replaceIndex.find(key);
        if (it == m_replaceIndex.end())
            return false;

        Image img = LoadImage(it->second.c_str());
        if (!img.data || img.width <= 0 || img.height <= 0)
        {
            if (img.data)
                UnloadImage(img);
            return false;
        }
        if (img.format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
            ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);

        outW = static_cast<uint32_t>(img.width);
        outH = static_cast<uint32_t>(img.height);
        const size_t byteCount = static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4u;
        outRgba.resize(byteCount);
        std::memcpy(outRgba.data(), img.data, byteCount);
        UnloadImage(img);
        return true;
    }
}
