#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

// One producer, one worker, strict order.
class VuGsChannel
{
public:
    // maxQueued bounds the commands (and copied data) the producer may run ahead.
    explicit VuGsChannel(size_t maxQueued = defaultQueueDepth());
    ~VuGsChannel();
    VuGsChannel(const VuGsChannel &) = delete;
    VuGsChannel &operator=(const VuGsChannel &) = delete;

    void post(std::function<void()> command);
    // Blocks until the queue is empty; rethrows the first command failure.
    void fence();
    bool onWorker() const;
    // PS2X_VU_GS_QUEUE (default 256): a short queue ties the EE to worker wake-ups.
    static size_t defaultQueueDepth();
    uint64_t posted() const { return m_posted; } // producer thread only

private:
    size_t m_maxQueued;

    void consume();

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::condition_variable m_space;
    std::deque<std::function<void()>> m_queue;
    std::exception_ptr m_failure;
    uint64_t m_posted = 0u;
    bool m_busy = false;
    bool m_closing = false;
    std::thread m_worker;
};

// PS2X_VU_GS_THREAD=1: VIF1 (and with it VU1) runs on the channel worker.
bool vuGsThreadEnabled();
// PS2X_GS_THREAD=1: the GS packet consumer runs on its own channel worker.
bool gsThreadEnabled();
