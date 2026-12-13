#include "runtime/ps2_memcard_image.h"

#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    constexpr uint64_t kImageBytes =
        static_cast<uint64_t>(MemcardImage::kPageCount) * MemcardImage::kPageBytes;

    bool pagesInRange(uint32_t page, uint32_t count)
    {
        return page < MemcardImage::kPageCount && count <= MemcardImage::kPageCount - page;
    }

    // Written beside the target and renamed, so a crash cannot leave half a card.
    void createErasedImage(const std::filesystem::path &path)
    {
        std::filesystem::path partial = path;
        partial += ".new";
        {
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            const std::vector<char> erased(kImageBytes, static_cast<char>(0xFF));
            out.write(erased.data(), static_cast<std::streamsize>(erased.size()));
            if (!out.flush())
                throw std::runtime_error("cannot create memory card '" + partial.string() + "'");
        }
        std::filesystem::rename(partial, path);
    }
}

MemcardImage::MemcardImage(const std::filesystem::path &path)
{
    if (!std::filesystem::exists(path))
        createErasedImage(path);
    const uint64_t size = std::filesystem::file_size(path);
    if (size != kImageBytes)
        throw std::runtime_error("'" + path.string() + "' is " + std::to_string(size) +
                                 " bytes, expected a raw card of " + std::to_string(kImageBytes));
    m_file.open(path, std::ios::binary | std::ios::in | std::ios::out);
    if (!m_file)
        throw std::runtime_error("cannot open memory card '" + path.string() + "' for writing");
}

bool MemcardImage::readPages(uint32_t page, uint32_t count, uint8_t *out)
{
    if (!pagesInRange(page, count))
        return false;
    m_file.clear();
    m_file.seekg(static_cast<std::streamoff>(page) * kPageBytes);
    m_file.read(reinterpret_cast<char *>(out),
                static_cast<std::streamsize>(count) * kPageBytes);
    return static_cast<bool>(m_file);
}

bool MemcardImage::writePages(uint32_t page, uint32_t count, const uint8_t *data)
{
    if (!pagesInRange(page, count))
        return false;
    m_file.clear();
    m_file.seekp(static_cast<std::streamoff>(page) * kPageBytes);
    m_file.write(reinterpret_cast<const char *>(data),
                 static_cast<std::streamsize>(count) * kPageBytes);
    // Flushed per write: the game is often closed by killing its window.
    return static_cast<bool>(m_file.flush());
}

bool MemcardImage::eraseBlock(uint32_t block)
{
    if (block >= kPageCount / kPagesPerBlock)
        return false;
    const std::vector<uint8_t> erased(kPagesPerBlock * kPageBytes, 0xFFu);
    return writePages(block * kPagesPerBlock, kPagesPerBlock, erased.data());
}
