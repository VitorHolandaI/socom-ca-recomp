// EE side of the VU1 thread.
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vif1_async.h"

#include <stdexcept>
#include <string>

extern void ps2Vif1AppendStalledTail(const uint8_t *data, uint32_t sizeBytes);

namespace
{
    constexpr uint32_t kVif1StatInt = 1u << 11;
    constexpr uint32_t kFbrstVu1DebugStops = (1u << 10) | (1u << 11);
}

void PS2Memory::setVu1Threaded(bool threaded)
{
    syncVu1Worker();
    m_vu1Threaded = threaded;
}

bool PS2Memory::onVu1Worker() const
{
    return m_vif1Async && m_vif1Async->channel.onWorker();
}

bool PS2Memory::vu1ThreadActive() const
{
    return m_vu1Threaded && !onVu1Worker();
}

bool PS2Memory::vif1Stalled() const
{
    if (!vu1ThreadActive() || !m_vif1Async || m_vif1Async->eeOwnsRegs)
        return (vif1_regs.stat & kVif1StatInt) != 0u;
    return m_vif1Async->stalled;
}

Vif1AsyncState &PS2Memory::claimVif1ForWorker()
{
    if (!m_vif1Async)
        m_vif1Async = std::make_unique<Vif1AsyncState>();
    Vif1AsyncState &async = *m_vif1Async;
    if (async.eeOwnsRegs)
    {
        async.scan = {vif1_regs.cycle, m_vif1PendingPath2ImageQwc};
        async.stalled = (vif1_regs.stat & kVif1StatInt) != 0u;
        async.eeOwnsRegs = false;
    }
    return async;
}

void PS2Memory::queueVif1Block(const uint8_t *data, uint32_t sizeBytes)
{
    Vif1AsyncState &async = claimVif1ForWorker();
    const std::optional<uint32_t> stall = scanVif1Block(async.scan, data, sizeBytes);
    const uint32_t used = stall.value_or(sizeBytes);
    async.segment.bytes.insert(async.segment.bytes.end(), data, data + used);
    async.segment.blockSizes.push_back(used);
    if (stall)
    {
        async.segment.stallsLast = true;
        async.stalled = true;
        queueCompletedDmacCause(0x80000000u | 5u); // INTC_VIF1
        ps2Vif1AppendStalledTail(data + used, sizeBytes - used);
    }
    if (stall || async.segment.bytes.size() >= kVif1SegmentBytes)
        flushVif1Segment();
}

void PS2Memory::flushVif1Segment()
{
    if (!vu1ThreadActive() || !m_vif1Async || m_vif1Async->segment.blockSizes.empty())
        return;
    // The worker cannot report a D/T stop back to the EE context.
    const uint32_t fbrst = m_vu1FbrstProvider ? m_vu1FbrstProvider() : 0u;
    if ((fbrst & kFbrstVu1DebugStops) != 0u)
        throw std::runtime_error("VU1 D/T stop enabled (FBRST=" + std::to_string(fbrst) +
                                 "), PS2X_VU_GS_THREAD needs bits 10 and 11 clear");
    auto segment = std::make_shared<Vif1Segment>(std::move(m_vif1Async->segment));
    m_vif1Async->segment = {};
    const size_t bytes = segment->bytes.size();
    appendVu1Command([this, segment] { runVif1Segment(*segment); }, bytes);
}

// A stall the scanner did not predict would silently reorder the stream.
void PS2Memory::runVif1Segment(const Vif1Segment &segment)
{
    const uint8_t *block = segment.bytes.data();
    for (size_t index = 0u; index < segment.blockSizes.size(); ++index)
    {
        const uint32_t size = segment.blockSizes[index];
        const bool expected = segment.stallsLast && index + 1u == segment.blockSizes.size();
        const std::optional<uint32_t> stall = executeVif1Block(block, size);
        if (stall.has_value() != expected || (stall && *stall != size))
            throw std::runtime_error(
                "VIF1 stall mismatch: stopped at " + (stall ? std::to_string(*stall) : "none") +
                ", predicted " + (expected ? std::to_string(size) : "none"));
        block += size;
    }
    // The last batch of a segment must not wait for the next XGKICK.
    if (m_gifArbiter)
        m_gifArbiter->flushPendingBatch();
}

void PS2Memory::runInVu1Order(std::function<void()> command)
{
    if (!vu1ThreadActive())
    {
        command();
        return;
    }
    Vif1AsyncState &async = claimVif1ForWorker();
    flushVif1Segment();
    appendVu1Command(std::move(command), 0u);
}

void PS2Memory::appendVu1Command(std::function<void()> command, size_t bytes)
{
    Vif1AsyncState &async = *m_vif1Async;
    async.pending.push_back(std::move(command));
    async.pendingBytes += bytes;
    if (!m_vu1Batching || async.pending.size() >= kVu1BatchCommands ||
        async.pendingBytes >= 2u * kVif1SegmentBytes)
        postVu1Pending();
}

void PS2Memory::postVu1Pending()
{
    if (!m_vif1Async || m_vif1Async->pending.empty())
        return;
    auto batch = std::make_shared<std::vector<std::function<void()>>>(std::move(m_vif1Async->pending));
    m_vif1Async->pending.clear();
    m_vif1Async->pendingBytes = 0u;
    m_vif1Async->channel.post([batch] { for (const auto &command : *batch) command(); });
}

// The EE is about to wait or has no more work: nothing may stay held back.
void PS2Memory::flushVu1Work()
{
    flushVif1Segment();
    postVu1Pending();
}

void PS2Memory::setVu1Batching(bool batching)
{
    if (!batching)
        flushVu1Work();
    m_vu1Batching = batching;
}

uint64_t PS2Memory::vu1CommandsPosted() const
{
    return m_vif1Async ? m_vif1Async->channel.posted() : 0u;
}

void PS2Memory::syncVu1Worker()
{
    if (onVu1Worker())
        return;
    if (m_vif1Async && !m_vif1Async->eeOwnsRegs)
    {
        flushVu1Work();
        m_vif1Async->channel.fence();
        m_vif1Async->eeOwnsRegs = true;
    }
}

// The GS thread trails the VU1 one: wait for it only once VU1 is idle.
// Plain VU1 syncs skip it, most of them never look at GS state.
void PS2Memory::syncGsWorker()
{
    syncVu1Worker();
    if (m_gifArbiter)
        m_gifArbiter->fence();
}

void PS2Memory::clearVif1Stat(uint32_t bits)
{
    runInVu1Order([this, bits] { vif1_regs.stat &= ~bits; });
    if ((bits & kVif1StatInt) != 0u && vu1ThreadActive() && m_vif1Async)
        m_vif1Async->stalled = false;
}
