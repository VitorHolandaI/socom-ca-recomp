#include "MiniTest.h"
#include "ps2_runtime.h"
#include "runtime/ps2_memcard_image.h"
#include "runtime/ps2_socom_memcard.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
    constexpr uint32_t kParam = 0x00100000u;
    constexpr uint32_t kBuffer = 0x00200000u;
    constexpr uint32_t kReturn = 0x00181234u;

    struct ScratchCardFile
    {
        std::filesystem::path path;
        explicit ScratchCardFile(const char *name)
            : path(std::filesystem::temp_directory_path() / name)
        {
            std::filesystem::remove(path);
        }
        ~ScratchCardFile() { std::filesystem::remove(path); }
    };

    struct FakeGuest
    {
        std::vector<uint8_t> rdram = std::vector<uint8_t>(PS2_RAM_SIZE, 0u);
        R5900Context ctx{};

        int32_t call(PS2Runtime::RecompiledFunction fn, uint32_t a0 = 0u, uint32_t a1 = 0u,
                     uint32_t a2 = 0u, uint32_t a3 = 0u)
        {
            const uint32_t args[] = {a0, a1, a2, a3};
            for (int i = 0; i < 4; ++i)
                ctx.r[4 + i] = _mm_set_epi64x(0, args[i]);
            ctx.r[31] = _mm_set_epi64x(0, kReturn);
            fn(rdram.data(), &ctx, nullptr);
            return static_cast<int32_t>(getRegU32(&ctx, 2));
        }

        uint32_t word(uint32_t address) const
        {
            uint32_t value = 0u;
            std::memcpy(&value, rdram.data() + address, sizeof(value));
            return value;
        }

        int32_t openSocket(uint32_t port)
        {
            std::memcpy(rdram.data() + kParam + 4u, &port, sizeof(port));
            return call(&ps2_socom_memcard::createSocket, kParam);
        }
    };
}

void register_ps2_socom_memcard_tests()
{
    MiniTest::Case("PS2SocomMemcard", [](TestCase &tc)
    {
        tc.Run("a new card image is 8 MB of erased bytes and keeps writes", [](TestCase &t)
        {
            ScratchCardFile file("ps2x_mc_new.ps2");
            std::vector<uint8_t> page(MemcardImage::kPageBytes, 0x5Au);
            std::vector<uint8_t> read(MemcardImage::kPageBytes, 0u);
            {
                MemcardImage card(file.path);
                t.IsTrue(card.readPages(100u, 1u, read.data()), "read");
                t.IsTrue(read == std::vector<uint8_t>(read.size(), 0xFFu), "erased");
                t.IsTrue(card.writePages(100u, 1u, page.data()), "write");
            }
            t.IsTrue(std::filesystem::file_size(file.path) == 8u * 1024u * 1024u, "8 MB");
            MemcardImage reopened(file.path);
            t.IsTrue(reopened.readPages(100u, 1u, read.data()) && read == page, "persisted");
            t.IsTrue(reopened.eraseBlock(100u / MemcardImage::kPagesPerBlock), "erase");
            t.IsTrue(reopened.readPages(100u, 1u, read.data()), "read after erase");
            t.IsTrue(read == std::vector<uint8_t>(read.size(), 0xFFu), "erased again");
        });

        tc.Run("a card image refuses bad pages and never truncates a foreign file", [](TestCase &t)
        {
            ScratchCardFile file("ps2x_mc_foreign.ps2");
            std::ofstream(file.path) << "not a card";
            bool threw = false;
            try
            {
                MemcardImage card(file.path);
            }
            catch (const std::runtime_error &)
            {
                threw = true;
            }
            t.IsTrue(threw, "wrong size is an error");
            t.IsTrue(std::filesystem::file_size(file.path) == 10u, "file left alone");
            std::filesystem::remove(file.path);
            MemcardImage card(file.path);
            std::vector<uint8_t> two(2u * MemcardImage::kPageBytes, 0u);
            t.IsFalse(card.readPages(MemcardImage::kPageCount - 1u, 2u, two.data()), "past end");
            t.IsFalse(card.eraseBlock(MemcardImage::kPageCount / MemcardImage::kPagesPerBlock),
                      "block past end");
        });

        tc.Run("only card slot 1 reports a card and it is new exactly once", [](TestCase &t)
        {
            ScratchCardFile file("ps2x_mc_ports.ps2");
            ps2_socom_memcard::setCard(std::make_unique<MemcardImage>(file.path));
            FakeGuest guest;
            const int32_t first = guest.openSocket(2u);
            const int32_t second = guest.openSocket(3u);
            t.IsTrue(first == 0 && second == 1, "two sockets");
            t.IsTrue(guest.openSocket(2u) == -1, "table full");
            t.IsTrue(guest.ctx.pc == kReturn, "returns to the caller");
            t.IsTrue(guest.call(&ps2_socom_memcard::isConnected, 0u) == 1, "slot 1");
            t.IsTrue(guest.call(&ps2_socom_memcard::isConnected, 1u) == 0, "slot 2 empty");
            t.IsTrue(guest.call(&ps2_socom_memcard::checkNewCard, 0u) == 2, "new");
            t.IsTrue(guest.call(&ps2_socom_memcard::checkNewCard, 0u) == 1, "known");
            t.IsTrue(guest.call(&ps2_socom_memcard::checkNewCard, 1u) == 0, "absent");
            t.IsTrue(guest.call(&ps2_socom_memcard::cardSpec, 0u, kBuffer) == 1, "spec");
            t.IsTrue(guest.word(kBuffer) == 512u && guest.word(kBuffer + 4u) == 16u &&
                         guest.word(kBuffer + 8u) == 16384u, "geometry");
            t.IsTrue(guest.call(&ps2_socom_memcard::deleteSocket, 0u) == 1, "delete");
            t.IsTrue(guest.call(&ps2_socom_memcard::isConnected, 0u) == 0, "closed");
            ps2_socom_memcard::setCard(nullptr);
        });

        tc.Run("guest pages round trip through the card", [](TestCase &t)
        {
            ScratchCardFile file("ps2x_mc_pages.ps2");
            ps2_socom_memcard::setCard(std::make_unique<MemcardImage>(file.path));
            FakeGuest guest;
            guest.openSocket(2u);
            std::memset(guest.rdram.data() + kBuffer, 0x33, 1024u);
            t.IsTrue(guest.call(&ps2_socom_memcard::writePages, 0u, kBuffer, 32u, 2u) == 2, "write");
            std::memset(guest.rdram.data() + kBuffer, 0, 1024u);
            t.IsTrue(guest.call(&ps2_socom_memcard::readPages, 0u, kBuffer, 32u, 2u) == 2, "read");
            t.IsTrue(guest.rdram[kBuffer + 1023u] == 0x33u, "data back");
            t.IsTrue(guest.call(&ps2_socom_memcard::eraseBlock, 0u, 2u) == 1, "erase");
            guest.call(&ps2_socom_memcard::readPages, 0u, kBuffer, 32u, 1u);
            t.IsTrue(guest.rdram[kBuffer] == 0xFFu, "erased");
            t.IsTrue(guest.call(&ps2_socom_memcard::readPages, 0u, PS2_RAM_SIZE - 4u, 0u, 1u) == 0,
                     "buffer past RAM is refused");
            ps2_socom_memcard::setCard(nullptr);
        });
    });
}
