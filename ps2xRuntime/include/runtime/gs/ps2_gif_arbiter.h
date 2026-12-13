#ifndef PS2_GIF_ARBITER_H
#define PS2_GIF_ARBITER_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class VuGsChannel;

enum class GifPathId : uint8_t
{
    Path1 = 1,
    Path2 = 2,
    Path3 = 3,
};

struct GifArbiterPacket
{
    GifPathId pathId;
    bool path2DirectHl = false;
    bool path3Image = false;
    std::vector<uint8_t> data;
};

class GifArbiter
{
public:
    using ProcessPacketFn = std::function<void(const uint8_t *, uint32_t)>;

    GifArbiter();
    explicit GifArbiter(ProcessPacketFn processFn);
    ~GifArbiter();
    GifArbiter(const GifArbiter &) = delete;
    GifArbiter &operator=(const GifArbiter &) = delete;

    void setProcessPacketFn(ProcessPacketFn fn) { m_processFn = std::move(fn); }

    void submit(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl = false);

    void drain();
    bool empty() const { return m_queue.empty(); }

    // PS2X_GS_THREAD: drain hands sorted packets to a GS thread, in order.
    // Only the thread that calls drain may toggle it or call the two below.
    void setGsThreaded(bool threaded);
    bool gsThreaded() const { return m_gsChannel != nullptr; }
    // Posts the batch drain is still holding back.
    void flushPendingBatch();
    // Returns once the GS thread processed everything drained so far.
    void fence();

private:
    using PacketBatch = std::vector<GifArbiterPacket>;

    ProcessPacketFn m_processFn;
    std::vector<GifArbiterPacket> m_queue;
    PacketBatch m_pendingBatch;
    size_t m_pendingBytes = 0u;
    std::atomic<bool> m_gsDirty{false};
    std::unique_ptr<VuGsChannel> m_gsChannel;

    void processPackets(const PacketBatch &batch) const;
    void sortQueue();
    static constexpr size_t kGsBatchBytes = 32u * 1024u;

    static bool isImagePacket(const uint8_t *data, uint32_t sizeBytes);
    static uint8_t pathPriority(GifPathId id);
};

#endif
