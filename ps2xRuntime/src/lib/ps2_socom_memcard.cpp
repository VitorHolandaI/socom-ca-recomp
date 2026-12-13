#include "runtime/ps2_socom_memcard.h"

#include "ps2_runtime.h"

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <iostream>

namespace
{
    // libmc2 3.0.2 socket table in SCUS-97545: two entries of 0x24 bytes.
    constexpr uint32_t kSocketTable = 0x009306C8u;
    constexpr uint32_t kSocketStride = 0x24u;
    constexpr uint32_t kSocketCount = 2u;
    constexpr uint32_t kUsed = 0x00u, kHandle = 0x04u, kPageSize = 0x08u;
    // +0x18 is unread by the library: port and "seen" live there, so a
    // savestate carries them.
    constexpr uint32_t kPortAndSeen = 0x18u;
    constexpr uint32_t kSeenBit = 0x100u;
    constexpr uint32_t kGeometry[4] = {MemcardImage::kPageBytes, MemcardImage::kPagesPerBlock,
                                       MemcardImage::kPageCount, 1u};
    // DBC numbers the pads 0-1 and the card slots 2-3; only slot 1 has a card.
    constexpr uint32_t kCardSlot1Port = 2u;
    // The library never moves more than this in one write.
    constexpr uint32_t kMaxTransferBytes = 0x2000u;

    std::unique_ptr<MemcardImage> g_card;
    PS2Runtime::RecompiledFunction g_guestEnd = nullptr;

    uint32_t readWord(uint8_t *rdram, uint32_t address)
    {
        uint32_t value = 0u;
        std::memcpy(&value, getMemPtr(rdram, address), sizeof(value));
        return value;
    }

    void writeWord(uint8_t *rdram, uint32_t address, uint32_t value)
    {
        std::memcpy(getMemPtr(rdram, address), &value, sizeof(value));
    }

    // Null unless the whole range is contiguous guest memory.
    uint8_t *guestRange(uint8_t *rdram, uint32_t address, uint32_t bytes)
    {
        uint8_t *first = getMemPtr(rdram, address);
        uint8_t *last = getMemPtr(rdram, address + bytes - 1u);
        const bool whole = first && last && last - first == static_cast<ptrdiff_t>(bytes - 1u);
        return whole ? first : nullptr;
    }

    uint32_t entryOf(uint32_t socket) { return kSocketTable + socket * kSocketStride; }

    bool cardPresent(uint8_t *rdram, uint32_t socket)
    {
        return g_card && socket < kSocketCount && readWord(rdram, entryOf(socket) + kUsed) != 0u &&
               (readWord(rdram, entryOf(socket) + kPortAndSeen) & 0xFFu) == kCardSlot1Port;
    }

    void finish(R5900Context *ctx, int32_t result)
    {
        setReturnS32(ctx, result);
        ctx->pc = getRegU32(ctx, 31);
    }

    // a0 = socket, a1 = buffer, a2 = first page, a3 = page count.
    int32_t transferPages(uint8_t *rdram, const R5900Context *ctx, bool write)
    {
        const uint32_t page = getRegU32(ctx, 6), count = getRegU32(ctx, 7);
        if (!cardPresent(rdram, getRegU32(ctx, 4)) || count == 0u ||
            count > kMaxTransferBytes / MemcardImage::kPageBytes)
            return 0;
        uint8_t *buffer = guestRange(rdram, getRegU32(ctx, 5), count * MemcardImage::kPageBytes);
        if (!buffer)
            return 0;
        const bool done = write ? g_card->writePages(page, count, buffer)
                                : g_card->readPages(page, count, buffer);
        if (!done)
            std::cerr << "[memcard] " << (write ? "write" : "read") << " failed at page " << page
                      << " count " << count << std::endl;
        return done ? static_cast<int32_t>(count) : 0;
    }

    // sceMc2End deletes DBC sockets for used entries; ours have no DBC socket.
    void endWithoutDbcSockets(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x001A89C0u)
            for (uint32_t socket = 0u; socket < kSocketCount; ++socket)
                writeWord(rdram, entryOf(socket) + kUsed, 0u);
        g_guestEnd(rdram, ctx, runtime);
    }

    // The three card commands that only need an acknowledgement.
    void acknowledge(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        finish(ctx, cardPresent(rdram, getRegU32(ctx, 4)) ? 1 : 0);
    }
}

namespace ps2_socom_memcard
{
    void setCard(std::unique_ptr<MemcardImage> card) { g_card = std::move(card); }

    void createSocket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t port = readWord(rdram, getRegU32(ctx, 4) + 4u);
        for (uint32_t socket = 0u; socket < kSocketCount; ++socket)
        {
            const uint32_t entry = entryOf(socket);
            if (readWord(rdram, entry + kUsed) != 0u)
                continue;
            std::memset(getMemPtr(rdram, entry), 0, kSocketStride);
            writeWord(rdram, entry + kUsed, 1u);
            writeWord(rdram, entry + kHandle, socket);
            std::memcpy(getMemPtr(rdram, entry + kPageSize), kGeometry, 3u * sizeof(uint32_t));
            writeWord(rdram, entry + kPortAndSeen, port & 0xFFu);
            std::cerr << "[memcard] socket " << socket << " opened for port " << port << std::endl;
            finish(ctx, static_cast<int32_t>(socket));
            return;
        }
        finish(ctx, -1);
    }

    void deleteSocket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t socket = getRegU32(ctx, 4);
        const bool used = socket < kSocketCount && readWord(rdram, entryOf(socket) + kUsed) != 0u;
        if (used)
            writeWord(rdram, entryOf(socket) + kUsed, 0u);
        finish(ctx, used ? 1 : 0);
    }

    void isConnected(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        acknowledge(rdram, ctx, runtime);
    }

    void cardSpec(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t socket = getRegU32(ctx, 4);
        uint8_t *out = guestRange(rdram, getRegU32(ctx, 5), sizeof(kGeometry));
        if (!cardPresent(rdram, socket) || !out)
            return finish(ctx, 0);
        std::memcpy(out, kGeometry, sizeof(kGeometry));
        std::memcpy(getMemPtr(rdram, entryOf(socket) + kPageSize), kGeometry, sizeof(kGeometry));
        finish(ctx, 1);
    }

    // 0 = no card, 2 = a card not seen before, 1 = the same card.
    void checkNewCard(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t socket = getRegU32(ctx, 4);
        if (!cardPresent(rdram, socket))
            return finish(ctx, 0);
        const uint32_t state = readWord(rdram, entryOf(socket) + kPortAndSeen);
        writeWord(rdram, entryOf(socket) + kPortAndSeen, state | kSeenBit);
        finish(ctx, (state & kSeenBit) ? 1 : 2);
    }

    // Eight bytes: reserved, second, minute, hour, day, month, 16-bit year.
    void readClock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        uint8_t *out = guestRange(rdram, getRegU32(ctx, 5), 8u);
        const std::time_t now = std::time(nullptr);
        const std::tm *local = std::localtime(&now);
        if (!cardPresent(rdram, getRegU32(ctx, 4)) || !out || !local)
            return finish(ctx, 0);
        const uint16_t year = static_cast<uint16_t>(local->tm_year + 1900);
        const uint8_t stamp[6] = {0u, static_cast<uint8_t>(local->tm_sec),
                                  static_cast<uint8_t>(local->tm_min),
                                  static_cast<uint8_t>(local->tm_hour),
                                  static_cast<uint8_t>(local->tm_mday),
                                  static_cast<uint8_t>(local->tm_mon + 1)};
        std::memcpy(out, stamp, sizeof(stamp));
        std::memcpy(out + sizeof(stamp), &year, sizeof(year));
        finish(ctx, 1);
    }

    void readPages(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        finish(ctx, transferPages(rdram, ctx, false));
    }

    void writePages(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        finish(ctx, transferPages(rdram, ctx, true));
    }

    void eraseBlock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const bool done = cardPresent(rdram, getRegU32(ctx, 4)) &&
                          g_card->eraseBlock(getRegU32(ctx, 5));
        finish(ctx, done ? 1 : 0);
    }

    void install(PS2Runtime &runtime)
    {
        const char *path = std::getenv("PS2X_MC_IMAGE");
        if (path == nullptr || *path == '\0')
            return;
        try
        {
            setCard(std::make_unique<MemcardImage>(path));
        }
        catch (const std::exception &error)
        {
            std::cerr << "[memcard] disabled: " << error.what() << std::endl;
            return;
        }
        const std::pair<uint32_t, PS2Runtime::RecompiledFunction> hooks[] = {
            {0x001A97A0u, &createSocket}, {0x001A98F0u, &deleteSocket},
            {0x001A9730u, &isConnected},  {0x001A8AA0u, &cardSpec},
            {0x001A8C78u, &checkNewCard}, {0x001A8D78u, &acknowledge},
            {0x001A8E50u, &acknowledge},  {0x001A8F40u, &acknowledge},
            {0x001A9078u, &readClock},    {0x001A9180u, &readPages},
            {0x001A9318u, &readPages},    {0x001A9338u, &writePages},
            {0x001A9600u, &eraseBlock}};
        g_guestEnd = runtime.lookupFunction(0x001A89C0u);
        bool complete = runtime.replaceFunction(0x001A89C0u, &endWithoutDbcSockets);
        for (const auto &[address, function] : hooks)
            complete = runtime.replaceFunction(address, function) && complete;
        std::cerr << "[memcard] card image " << path << (complete ? "" : " (hooks incomplete)")
                  << std::endl;
    }
}
