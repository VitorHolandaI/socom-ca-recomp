#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/ps2_vu_gs_channel.h"
#include <algorithm>
#include <cstring>

extern uint32_t g_diagGifPath;

GifArbiter::GifArbiter() = default;

GifArbiter::GifArbiter(ProcessPacketFn processFn)
    : m_processFn(std::move(processFn))
{
}

GifArbiter::~GifArbiter()
{
    // The worker calls m_processFn, so it must stop before the members go.
    m_gsChannel.reset();
}

bool GifArbiter::isImagePacket(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes < 16u)
        return false;

    uint64_t tagLo = 0;
    std::memcpy(&tagLo, data, sizeof(tagLo));
    const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
    return flg == 2u;
}

void GifArbiter::submit(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!data || sizeBytes < 16 || !m_processFn)
        return;

    GifArbiterPacket pkt;
    pkt.pathId = pathId;
    pkt.path2DirectHl = (pathId == GifPathId::Path2) && path2DirectHl;
    pkt.path3Image = (pathId == GifPathId::Path3) && isImagePacket(data, sizeBytes);
    pkt.data.resize(sizeBytes);
    std::memcpy(pkt.data.data(), data, sizeBytes);
    m_queue.push_back(std::move(pkt));
}

void GifArbiter::sortQueue()
{
    std::stable_sort(m_queue.begin(), m_queue.end(),
                     [](const GifArbiterPacket &a, const GifArbiterPacket &b)
                     {
                         // DIRECTHL cannot preempt PATH3 IMAGE transfers.
                         if (a.path2DirectHl != b.path2DirectHl || a.path3Image != b.path3Image)
                         {
                             if (a.path3Image && b.path2DirectHl)
                                 return true;
                             if (a.path2DirectHl && b.path3Image)
                                 return false;
                         }
                         return pathPriority(a.pathId) < pathPriority(b.pathId);
                     });
}

void GifArbiter::processPackets(const PacketBatch &batch) const
{
    for (const GifArbiterPacket &pkt : batch)
    {
        if (pkt.data.empty())
            continue;
        g_diagGifPath = (pkt.pathId == GifPathId::Path1) ? 1u
                        : ((pkt.pathId == GifPathId::Path2) ? 2u : 3u);
        m_processFn(pkt.data.data(), static_cast<uint32_t>(pkt.data.size()));
    }
}

void GifArbiter::drain()
{
    if (!m_processFn)
        return;

    sortQueue();
    if (!m_gsChannel)
    {
        processPackets(m_queue);
        m_queue.clear();
        return;
    }
    // One command per ~32 KB: a mutex round trip per XGKICK costs more.
    for (GifArbiterPacket &pkt : m_queue)
    {
        m_pendingBytes += pkt.data.size();
        m_pendingBatch.push_back(std::move(pkt));
    }
    m_queue.clear();
    if (m_pendingBytes >= kGsBatchBytes)
        flushPendingBatch();
}

void GifArbiter::flushPendingBatch()
{
    if (!m_gsChannel || m_pendingBatch.empty())
        return;
    auto batch = std::make_shared<PacketBatch>(std::move(m_pendingBatch));
    m_pendingBatch.clear();
    m_pendingBytes = 0u;
    m_gsDirty.store(true, std::memory_order_release);
    m_gsChannel->post([this, batch] { processPackets(*batch); });
}

void GifArbiter::fence()
{
    if (!m_gsChannel || m_gsChannel->onWorker())
        return;
    flushPendingBatch();
    if (!m_gsDirty.load(std::memory_order_acquire))
        return;
    m_gsDirty.store(false, std::memory_order_relaxed);
    m_gsChannel->fence();
}

void GifArbiter::setGsThreaded(bool threaded)
{
    if (threaded == (m_gsChannel != nullptr))
        return;
    if (threaded)
    {
        m_gsChannel = std::make_unique<VuGsChannel>();
        return;
    }
    flushPendingBatch();
    m_gsChannel->fence();
    m_gsChannel.reset();
    m_gsDirty.store(false, std::memory_order_relaxed);
}

uint8_t GifArbiter::pathPriority(GifPathId id)
{
    return static_cast<uint8_t>(id);
}
