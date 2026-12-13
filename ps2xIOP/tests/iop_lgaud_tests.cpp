#include "iop_compat_test_support.h"

#include <cstring>
#include <vector>

namespace
{
    using namespace iop_test;

    constexpr uint32_t kLgaudSid = 0x50494C42u;
    constexpr uint32_t kBufAddr = 0x800u;

    class FakeHeadset final : public HeadsetAudioDevice
    {
    public:
        bool isAvailable = true;
        bool opened = false;
        bool recording = false;
        bool playback = false;
        uint32_t lastRate = 0u;
        uint32_t lastChannels = 0u;
        uint32_t lastBits = 0u;
        std::vector<uint8_t> micBytes;
        std::vector<uint8_t> playedBytes;
        uint32_t volumes[2]{100u, 100u};

        bool available() const override { return isAvailable; }
        bool open(uint32_t sampleRate, uint32_t channels, uint32_t bitsPerSample) override
        {
            opened = true;
            lastRate = sampleRate;
            lastChannels = channels;
            lastBits = bitsPerSample;
            return true;
        }
        void close() override
        {
            opened = false;
            recording = false;
            playback = false;
        }
        void setRecording(bool active) override { recording = active; }
        uint32_t availableRecordingBytes() const override { return static_cast<uint32_t>(micBytes.size()); }
        uint32_t readRecording(uint8_t *destination, uint32_t maxBytes) override
        {
            const uint32_t n = std::min<uint32_t>(maxBytes, static_cast<uint32_t>(micBytes.size()));
            if (n > 0u)
            {
                std::memcpy(destination, micBytes.data(), n);
                micBytes.erase(micBytes.begin(), micBytes.begin() + n);
            }
            return n;
        }
        void setPlaybackActive(bool active) override { playback = active; }
        void writePlayback(const uint8_t *source, uint32_t bytes) override
        {
            playedBytes.insert(playedBytes.end(), source, source + bytes);
        }
        uint32_t remainingPlaybackBytes() const override { return 0u; }
        void setVolume(uint32_t channel, uint32_t volume) override
        {
            if (channel < 2u)
                volumes[channel] = volume;
        }
        uint32_t getVolume(uint32_t channel) const override
        {
            return channel < 2u ? volumes[channel] : 0u;
        }
    };

    class HeadsetHost final : public IopHost
    {
    public:
        Host base;
        FakeHeadset *headset = nullptr;

        HeadsetAudioDevice *headsetAudioDevice() override { return headset; }
        bool readGuest(uint32_t a, void *d, size_t s) const override { return base.readGuest(a, d, s); }
        bool writeGuest(uint32_t a, const void *s, size_t sz) override { return base.writeGuest(a, s, sz); }
        bool zeroGuest(uint32_t a, size_t s) override { return base.zeroGuest(a, s); }
        bool normalizeGuestAddress(uint32_t a, uint32_t &n) const override { return base.normalizeGuestAddress(a, n); }
        uint32_t allocateIopHandle(IopHandleKind k) override { return base.allocateIopHandle(k); }
        uint32_t allocateGuest(uint32_t s, uint32_t a) override { return base.allocateGuest(s, a); }
        void freeGuest(uint32_t a) override { base.freeGuest(a); }
        void audioCommand(uint32_t sid, uint32_t fn, GuestBuffer s, GuestBuffer r) override
        {
            base.audioCommand(sid, fn, s, r);
        }
        std::string hostPath(HostPathKind k) const override { return base.hostPath(k); }
        std::string translateGuestPath(std::string_view p) const override { return base.translateGuestPath(p); }
        uint64_t openHostFile(std::string_view p) override { return base.openHostFile(p); }
        bool hostFileSize(uint64_t h, uint64_t &s) const override { return base.hostFileSize(h, s); }
        bool readHostFile(uint64_t h, uint64_t o, void *d, size_t s, size_t &r) override
        {
            return base.readHostFile(h, o, d, s, r);
        }
        void closeHostFile(uint64_t h) override { base.closeHostFile(h); }
        int32_t memoryCard(const MemoryCardRequest &r) override { return base.memoryCard(r); }
        bool hasGuestFunction(uint32_t a) const override { return base.hasGuestFunction(a); }
        bool invokeGuestFunction(uint64_t t, uint32_t a, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t *r) override
        {
            return base.invokeGuestFunction(t, a, a0, a1, a2, a3, r);
        }
        void log(LogLevel l, std::string_view m) override { base.log(l, m); }
    };

    RpcRequest aliasedCall(uint32_t fn)
    {
        RpcRequest req{};
        req.sid = kLgaudSid;
        req.function = fn;
        req.send = {kBufAddr, 0x840u};
        req.receive = {kBufAddr, 0x840u};
        return req;
    }

    void writeWord(Host &host, uint32_t offset, uint32_t value)
    {
        require(host.writeGuest(kBufAddr + offset, &value, sizeof(value)), "writeGuest failed");
    }

    uint32_t readWord(const Host &host, uint32_t offset)
    {
        return host.word(kBufAddr + offset);
    }

    void noHeadsetReportsNoDeviceAfterInit()
    {
        HeadsetHost host;
        IopSubsystem iop(host);
        require(iop.handleRpc(aliasedCall(0x10u)).handled, "init not handled");
        require(readWord(host.base, 0x00u) == 0u, "init status");
        require(readWord(host.base, 0x08u) == 0x010A0100u, "init version");
        require(readWord(host.base, 0x20u) == 0x10000u, "init reports the stream size LGAUD.IRX uses");

        require(iop.handleRpc(aliasedCall(1u)).handled, "enumerate not handled");
        require(readWord(host.base, 0x00u) == 0x80000001u, "enumerate without headset must return no device");
    }

    void enumerateOpenAndReadExactMicBytes()
    {
        FakeHeadset mic;
        mic.micBytes = {0x11u, 0x22u, 0x33u, 0x44u};
        HeadsetHost host;
        host.headset = &mic;
        IopSubsystem iop(host);

        writeWord(host.base, 0x08u, 0u);
        require(iop.handleRpc(aliasedCall(1u)).handled, "enumerate not handled");
        require(readWord(host.base, 0x00u) == 0u, "enumerate device 0 ok");
        uint8_t fmtCount = 0u;
        require(host.base.readGuest(kBufAddr + 0x20u + 0x62u, &fmtCount, 1u), "read fmtCount");
        require(fmtCount == 1u, "format count must be 1");

        writeWord(host.base, 0x08u, 1u);
        require(iop.handleRpc(aliasedCall(1u)).handled, "enumerate 1 not handled");
        require(readWord(host.base, 0x00u) == 0x80000001u, "device 1 must report no device");

        writeWord(host.base, 0x20u, 0x00010101u);
        require(iop.handleRpc(aliasedCall(2u)).handled, "open not handled");
        require(readWord(host.base, 0x00u) == 0u && readWord(host.base, 0x0Cu) == 1u, "open returns handle 1");
        require(mic.opened, "headset must be opened");

        require(iop.handleRpc(aliasedCall(4u)).handled, "start rec not handled");
        require(mic.recording, "recording started");

        writeWord(host.base, 0x20u, 16u);
        require(iop.handleRpc(aliasedCall(8u)).handled, "read not handled");
        require(readWord(host.base, 0x00u) == 0u, "read status ok");
        require(readWord(host.base, 0x20u) == 4u, "read must return exact 4 bytes, never pad silence");

        writeWord(host.base, 0x20u, 16u);
        require(iop.handleRpc(aliasedCall(8u)).handled, "second read not handled");
        require(readWord(host.base, 0x20u) == 0u, "empty mic buffer must return 0 bytes");

        require(iop.handleRpc(aliasedCall(3u)).handled, "close not handled");
        require(!mic.opened, "headset closed");
    }

    // SOCOM CA drains the mic 9000 bytes at a time when the talk button goes down.
    void readsTheBlockSizeTheGameAsksFor()
    {
        FakeHeadset mic;
        for (uint32_t i = 0u; i < 9000u; ++i)
            mic.micBytes.push_back(static_cast<uint8_t>(i * 7u));
        HeadsetHost host;
        host.headset = &mic;
        IopSubsystem iop(host);

        writeWord(host.base, 0x20u, 9000u);
        RpcRequest read = aliasedCall(8u);
        read.send.size = 0x30u;
        read.receive.size = 0x2360u;
        require(iop.handleRpc(read).handled, "read not handled");
        require(readWord(host.base, 0x20u) == 9000u, "the whole block comes back in one read");
        uint8_t last = 0u;
        require(host.base.readGuest(kBufAddr + 0x30u + 8999u, &last, 1u), "read last byte");
        require(last == static_cast<uint8_t>(8999u * 7u), "the last sample reaches the guest");
    }
}

int main()
{
    const Test tests[] = {
        {"lgaud reports no device when headset is absent", noHeadsetReportsNoDeviceAfterInit},
        {"lgaud enumerates, opens, and reads exact available mic bytes", enumerateOpenAndReadExactMicBytes},
        {"lgaud reads the block size the game asks for", readsTheBlockSizeTheGameAsksFor},
    };
    return run(tests);
}
