#include "runtime/ps2_vu_gs_channel.h"

#include <cstdlib>
#include <utility>

bool vuGsThreadEnabled()
{
    static const bool enabled = std::getenv("PS2X_VU_GS_THREAD") != nullptr;
    return enabled;
}

bool gsThreadEnabled()
{
    static const bool enabled = std::getenv("PS2X_GS_THREAD") != nullptr;
    return enabled;
}

size_t VuGsChannel::defaultQueueDepth()
{
    const char *text = std::getenv("PS2X_VU_GS_QUEUE");
    const long value = text ? std::strtol(text, nullptr, 10) : 0;
    return value >= 1 && value <= 65536 ? static_cast<size_t>(value) : 256u;
}

VuGsChannel::VuGsChannel(size_t maxQueued) : m_maxQueued(maxQueued), m_worker([this] { consume(); }) {}

VuGsChannel::~VuGsChannel()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_closing = true;
    }
    m_wake.notify_one();
    m_worker.join();
}

void VuGsChannel::post(std::function<void()> command)
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        // Bounds the copied data when the EE runs far ahead of the worker.
        m_space.wait(lock, [this] { return m_queue.size() < m_maxQueued; });
        m_queue.push_back(std::move(command));
        ++m_posted;
    }
    m_wake.notify_one();
}

void VuGsChannel::fence()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_idle.wait(lock, [this] { return m_queue.empty() && !m_busy; });
    if (m_failure)
        std::rethrow_exception(std::exchange(m_failure, nullptr));
}

bool VuGsChannel::onWorker() const
{
    return std::this_thread::get_id() == m_worker.get_id();
}

void VuGsChannel::consume()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true)
    {
        m_wake.wait(lock, [this] { return m_closing || !m_queue.empty(); });
        if (m_queue.empty())
            return;
        const std::function<void()> command = std::move(m_queue.front());
        m_queue.pop_front();
        m_space.notify_one();
        m_busy = true;
        // After a failure the state is suspect: drop work until fence() reports.
        const bool poisoned = m_failure != nullptr;
        lock.unlock();
        std::exception_ptr failure;
        try
        {
            if (!poisoned)
                command();
        }
        catch (...)
        {
            failure = std::current_exception(); // handed to the next fence()
        }
        lock.lock();
        if (failure && !m_failure)
            m_failure = failure;
        m_busy = false;
        if (m_queue.empty())
            m_idle.notify_all();
    }
}
