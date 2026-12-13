#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>

// An 8 MB PS2 card stored as raw 512-byte pages (no ECC) in one host file.
// Creates an erased card if absent; throws instead of touching any other file.
// Example: MemcardImage card("memcard0.ps2"); card.readPages(0, 1, buffer);
class MemcardImage
{
public:
    static constexpr uint32_t kPageBytes = 512u;
    static constexpr uint32_t kPagesPerBlock = 16u;
    static constexpr uint32_t kPageCount = 16384u;

    explicit MemcardImage(const std::filesystem::path &path);

    bool readPages(uint32_t page, uint32_t count, uint8_t *out);
    bool writePages(uint32_t page, uint32_t count, const uint8_t *data);
    bool eraseBlock(uint32_t block);

private:
    std::fstream m_file;
};
