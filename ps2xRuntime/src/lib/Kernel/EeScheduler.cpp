#include "runtime/ee_scheduler.h"

#include "../ee/ee_internal.h"
#include "ps2_log.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_vblank_pacing.h"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace
{
    constexpr int KE_OK = 0;
    constexpr int KE_ERROR = -1;
    constexpr int KE_ILLEGAL_PRIORITY = -403;
    constexpr int KE_ILLEGAL_THID = -406;
    constexpr int KE_UNKNOWN_THID = -407;
    constexpr int KE_UNKNOWN_SEMID = -408;
    constexpr int KE_UNKNOWN_EVFID = -409;
    constexpr int KE_DORMANT = -413;
    constexpr int KE_NOT_DORMANT = -414;
    constexpr int KE_NOT_SUSPEND = -415;
    constexpr int KE_NOT_WAIT = -416;
    constexpr int KE_RELEASE_WAIT = -418;
    constexpr int KE_SEMA_ZERO = -419;
    constexpr int KE_SEMA_OVF = -420;
    constexpr int KE_EVF_COND = -421;
    constexpr int KE_WAIT_DELETE = -425;

    constexpr uint32_t WEF_OR = 0x01u;
    constexpr uint32_t WEF_CLEAR = 0x10u;
    constexpr uint32_t WEF_CLEAR_ALL = 0x20u;
    constexpr auto kVBlankPeriod = std::chrono::microseconds(16667);
    constexpr auto kVBlankDuration = std::chrono::microseconds(500);
    constexpr uint64_t kAlarmTickMicroseconds = 64u;
    constexpr uint32_t kDebugPublishDispatchInterval = 4096u;

    constexpr uint64_t microsecondsToEeCycles(uint64_t microseconds)
    {
        return (microseconds * EeScheduler::kEeClockHz + 999999ull) / 1000000ull;
    }

    std::chrono::nanoseconds eeCyclesToHostDuration(uint64_t cycles)
    {
        constexpr uint64_t kNanosecondsPerSecond = 1000000000ull;
        const uint64_t wholeSeconds = cycles / EeScheduler::kEeClockHz;
        const uint64_t remainingCycles = cycles % EeScheduler::kEeClockHz;
        const uint64_t remainingNanoseconds = (remainingCycles * kNanosecondsPerSecond + EeScheduler::kEeClockHz - 1u) / EeScheduler::kEeClockHz;
        return std::chrono::seconds(wholeSeconds) + std::chrono::nanoseconds(remainingNanoseconds);
    }

    constexpr uint64_t kVBlankPeriodCycles = microsecondsToEeCycles(16667u);
    constexpr uint64_t kVBlankDurationCycles = microsecondsToEeCycles(500u);
    constexpr uint64_t kAlarmTickCycles = microsecondsToEeCycles(kAlarmTickMicroseconds);

    template <typename Map>
    int allocatePositiveId(int &nextId, const Map &objects)
    {
        const int first = std::max(1, nextId);
        int candidate = first;
        do
        {
            if (!objects.contains(candidate))
            {
                nextId = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
                return candidate;
            }
            candidate = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
        } while (candidate != first);
        return 0;
    }
}

EeScheduler::EeScheduler(PS2Runtime &runtime)
    : m_runtime(runtime)
{
}

EeScheduler::~EeScheduler()
{
    requestStop();
}

void EeScheduler::reset(uint8_t *rdram, const R5900Context &mainContext)
{
    m_executorThread = std::this_thread::get_id();
    m_rdram = rdram;
    m_readyQueues = {};
    m_threads.clear();
    m_semaphores.clear();
    m_eventFlags.clear();
    m_alarms.clear();
    m_intcHandlers.clear();
    m_dmacHandlers.clear();
    m_nextThreadId = kFirstThreadId;
    m_nextInvocationThreadId = -1;
    m_nextSemaphoreId = 1;
    m_nextEventFlagId = 1;
    m_nextAlarmId = 1;
    m_nextIntcHandlerId = 1;
    m_nextDmacHandlerId = 1;
    m_intcHeadOrder = 0;
    m_intcTailOrder = 1000;
    m_dmacHeadOrder = 0;
    m_dmacTailOrder = 1000;
    m_enabledIntcMask = 0xFFFFFFFFu;
    m_enabledDmacMask = 0xFFFFFFFFu;
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    m_insideInterrupt = false;
    m_pendingEeTimerInterrupts = 0u;
    m_eeCycle = 0u;
    m_sliceEndCycle = kDefaultTimeSliceCycles;
    m_stopRequested.store(false, std::memory_order_release);
    m_checkpointPending.store(false, std::memory_order_release);
    m_debugPublishCountdown = 0u;
    {
        std::lock_guard lock(m_eventMutex);
        m_events.clear();
        m_deadlines.clear();
        m_pendingInvocations.clear();
    }
    m_eventSequence = 0;
    m_invocationSequence = 0;
    m_vsyncTick = 0;
    m_vsyncFlagAddress = 0;
    m_vsyncTickAddress = 0;
    m_gsVSyncCallback = 0;
    m_gsVSyncCallbackGp = 0;
    m_gsVSyncCallbackSp = 0;
    m_runtime.memory().gs().vsyncTick.store(0u, std::memory_order_release);
    m_runtime.memory().resetEeTimers();

    GuestThread main{};
    main.id = kMainThreadId;
    main.context = mainContext;
    main.entry = mainContext.pc;
    // $sp is live execution state, not the stable initial stack descriptor
    // returned by ReferThreadStatus. SetupThread records that metadata.
    main.stack = 0u;
    main.gp = getRegU32(&mainContext, 28);
    main.initialPriority = 0;
    main.currentPriority = 0;
    main.status = EeThreadStatus::Ready;
    m_threads.emplace(main.id, std::move(main));
    m_readyQueues[0].push_back(kMainThreadId);
    scheduleEvent(m_eeCycle + kVBlankPeriodCycles,
                  std::chrono::steady_clock::now() + kVBlankPeriod,
                  EeEvent{EeEventType::VBlankStart, 0, 0});
    publishSnapshot();
}

void EeScheduler::run()
{
    assertExecutor();
    m_running.store(true, std::memory_order_release);

    while (!m_stopRequested.load(std::memory_order_acquire))
    {
        processPendingEvents();
        if (m_stopRequested.load(std::memory_order_acquire))
        {
            break;
        }
        if (m_stateIoPending.load(std::memory_order_acquire))
        {
            processPendingStateIo();
        }

        if (m_currentThreadId == 0)
        {
            GuestThread *next = selectReady();
            if (!next && m_pendingInvocations.empty())
            {
                copyMainContextToRuntime();
                publishIdleDebugContext();
                publishSnapshot();
                waitForEvent();
                continue;
            }
            if (next)
            {
                makeRunning(*next);
            }
            else
            {
                GuestThread *owner = &acquireInvocationThread();
                GuestInvocation invocation = std::move(m_pendingInvocations.front());
                m_pendingInvocations.pop_front();
                owner->status = EeThreadStatus::Running;
                m_currentThreadId = owner->id;
                renewTimeSlice();
                if (getRegU32(&invocation.context, 29) == 0u)
                {
                    SET_GPR_U32(&invocation.context, 29, invocationStackTop());
                }
                owner->invocations.push_back(std::move(invocation));
            }
        }

        GuestThread *running = currentThread();
        assert(running != nullptr);
        if (running->resumeCompletion)
        {
            auto completion = std::move(running->resumeCompletion);
            running->resumeCompletion = {};
            try
            {
                completion(running->activeContext());
            }
            catch (const EeDispatcherTransfer &)
            {
            }
            if (m_currentThreadId == 0)
            {
                continue;
            }
        }
        R5900Context &context = running->activeContext();
        if (m_debugPublishCountdown == 0u)
        {
            copyMainContextToRuntime();
            publishSnapshot();
            m_debugPublishCountdown = kDebugPublishDispatchInterval - 1u;
        }
        else
        {
            --m_debugPublishCountdown;
        }

        publishDebugContext(context);

        if (context.pc == 0u)
        {
            if (!running->invocations.empty())
            {
                GuestInvocation completed = std::move(running->invocations.back());
                running->invocations.pop_back();
                if (completed.onComplete)
                {
                    try
                    {
                        completed.onComplete(completed.context, running->activeContext());
                    }
                    catch (const EeDispatcherTransfer &)
                    {
                    }
                }
                continue;
            }
            makeDormant(*running);
            m_currentThreadId = 0;
            copyMainContextToRuntime();
            publishIdleDebugContext();
            publishSnapshot();
            continue;
        }

        if (!m_pendingInvocations.empty() && running->invocations.empty())
        {
            GuestInvocation invocation = std::move(m_pendingInvocations.front());
            m_pendingInvocations.pop_front();
            if (getRegU32(&invocation.context, 29) == 0u)
            {
                SET_GPR_U32(&invocation.context, 29, invocationStackTop());
            }
            running->invocations.push_back(std::move(invocation));
            continue;
        }

        if (!m_runtime.hasFunction(context.pc))
        {
            if (!running->invocations.empty())
            {
                context.pc = 0u;
            }
            else
            {
                const ps2_ee_interp::Outcome outcome =
                    ps2_ee_interp::runCall(m_rdram, &context, &m_runtime, context.pc);
                if (outcome == ps2_ee_interp::Outcome::Completed ||
                    outcome == ps2_ee_interp::Outcome::Yielded)
                {
                    continue;
                }
                m_runtime.reportMissingFunction(m_rdram,
                                                &context,
                                                context.pc,
                                                context.pc,
                                                PS2Runtime::GuestBranchKind::DirectJump,
                                                "EE scheduler");
                makeDormant(*running);
                m_currentThreadId = 0;
            }
            continue;
        }
        PS2Runtime::RecompiledFunction function = m_runtime.lookupFunction(context.pc);

        if (checkpointDue(kGuestDispatchCycles))
        {
            static const bool probeScheduler = std::getenv("PS2X_PROBE_SCHED") != nullptr;
            static int probeLogs = 0;
            if (probeScheduler && probeLogs < 6)
            {
                ++probeLogs;
                size_t deadlineCount = 0u;
                size_t eventCount = 0u;
                {
                    std::lock_guard lock(m_eventMutex);
                    deadlineCount = m_deadlines.size();
                    eventCount = m_events.size();
                }
                std::cerr << "[sched] checkpoint pending: eeCycle=" << m_eeCycle
                          << " nextDeadline=" << m_nextDeadlineCycle.load(std::memory_order_acquire)
                          << " deadlines=" << deadlineCount
                          << " events=" << eventCount
                          << " pending=" << m_checkpointPending.load(std::memory_order_acquire)
                          << " pc=0x" << std::hex << context.pc << std::dec << std::endl;
            }
            continue;
        }

        try
        {
            static const bool traceDispatch = std::getenv("PS2X_TRACE_DISPATCH") != nullptr;
            static int traceCount = 0;
            const uint32_t entryPc = context.pc;
            m_insideInterrupt = !running->invocations.empty() && running->invocations.back().kind == GuestInvocationKind::Interrupt;
            m_guestExecuting.store(true, std::memory_order_release);
            function(m_rdram, &context, &m_runtime);
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
            if (traceDispatch && traceCount < 40 && context.pc == 0x00188DECu)
            {
                ++traceCount;
                uint32_t raValue = 0u;
                std::memcpy(&raValue, &context.r[31], sizeof(raValue));
                std::cerr << "[trace] 0x" << std::hex << entryPc << " -> 0x" << context.pc
                          << " ra=0x" << raValue << std::dec << std::endl;
            }

            static const bool pcSample = std::getenv("PS2X_PC_SAMPLE") != nullptr;
            static uint64_t dispatchCount = 0u;
            if (pcSample)
            {
                ++dispatchCount;
                if ((dispatchCount % 500000u) == 0u)
                {
                    std::cerr << "[pc] dispatch=" << dispatchCount << " pc=0x" << std::hex
                              << context.pc << std::dec << std::endl;
                }
            }
        }
        catch (const EeDispatcherTransfer &)
        {
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
        }
        catch (...)
        {
            m_guestExecuting.store(false, std::memory_order_release);
            m_running.store(false, std::memory_order_release);
            publishSnapshot();
            throw;
        }

        processPendingEvents();
        if (m_rescheduleRequested && m_currentThreadId != 0)
        {
            GuestThread *preempted = currentThread();
            assert(preempted != nullptr);
            enqueueReady(*preempted, !m_timeSliceExpired);
            m_currentThreadId = 0;
            m_rescheduleRequested = false;
            m_timeSliceExpired = false;
        }
    }

    m_guestExecuting.store(false, std::memory_order_release);
    m_running.store(false, std::memory_order_release);
    copyMainContextToRuntime();
    publishSnapshot();
}

void EeScheduler::requestStop()
{
    m_stopRequested.store(true, std::memory_order_release);
    m_checkpointPending.store(true, std::memory_order_release);
    m_eventCv.notify_all();
}

void EeScheduler::postEvent(EeEvent event)
{
    if (event.type == EeEventType::Stop)
    {
        requestStop();
        return;
    }

    {
        std::lock_guard lock(m_eventMutex);
        m_events.push_back(event);
        m_checkpointPending.store(true, std::memory_order_release);
    }
    m_eventCv.notify_one();
}

bool EeScheduler::checkpointDue(uint32_t cycles) noexcept
{
    accountCycles(cycles);

    if (m_checkpointPending.load(std::memory_order_acquire) ||
        m_stopRequested.load(std::memory_order_acquire))
    {
        return true;
    }

    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    if (nextEventCycle != 0u && m_eeCycle >= nextEventCycle)
    {
        m_checkpointPending.store(true, std::memory_order_release);
        return true;
    }

    if (m_eeCycle < m_sliceEndCycle)
    {
        return false;
    }

    const GuestThread *running = currentThread();
    if (running != nullptr && hasReadyAtOrAbovePriority(running->currentPriority))
    {
        m_rescheduleRequested = true;
        m_timeSliceExpired = true;
        return true;
    }

    renewTimeSlice();
    return false;
}

void EeScheduler::accountCycles(uint32_t cycles) noexcept
{
    const uint64_t elapsed = std::max<uint64_t>(1u, cycles);
    m_eeCycle += elapsed;
    m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(elapsed);
    m_runtime.advanceIopEeCycles(elapsed);
    if (m_pendingEeTimerInterrupts != 0u)
    {
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

bool EeScheduler::isExecutingGuest() const noexcept
{
    return m_guestExecuting.load(std::memory_order_acquire);
}

void EeScheduler::setupCurrentThread(uint32_t stack, uint32_t stackSize, uint32_t gp)
{
    assertExecutor();
    GuestThread *target = currentThread();
    if (!target)
    {
        return;
    }

    target->stack = stack;
    target->stackSize = stackSize;
    target->gp = gp;
    publishSnapshot();
}

int EeScheduler::createThread(const EeThreadCreateParams &params)
{
    assertExecutor();
    if (params.priority < 1 || params.priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    const int id = allocateThreadId();
    if (id == 0)
    {
        return KE_ERROR;
    }

    GuestThread thread{};
    thread.id = id;
    thread.entry = params.entry;
    thread.stack = params.stack;
    thread.stackSize = params.stackSize;
    thread.gp = params.gp;
    thread.attr = params.attr;
    thread.option = params.option;
    thread.initialPriority = params.priority;
    thread.currentPriority = params.priority;
    thread.status = EeThreadStatus::Dormant;
    m_threads.emplace(id, std::move(thread));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteThread(int id, uint32_t &ownedStack)
{
    assertExecutor();
    ownedStack = 0;
    if (id <= kMainThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    auto it = m_threads.find(id);
    if (it == m_threads.end())
    {
        return KE_UNKNOWN_THID;
    }
    if (it->second.status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }
    if (it->second.ownsStack)
    {
        ownedStack = it->second.stack;
    }
    m_threads.erase(it);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::startThread(int id, uint32_t arg, const R5900Context &caller, bool interruptSafe)
{
    assertExecutor();
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }

    target->context = R5900Context{};
    target->context.pc = target->entry;
    target->arg = arg;
    target->suspendCount = 0;
    target->wakeupCount = 0;
    target->wait = {};
    SET_GPR_U32(&target->context, 4, arg);
    SET_GPR_U32(&target->context, 28, target->gp != 0u ? target->gp : getRegU32(&caller, 28));
    const uint32_t stackTop = target->stack != 0u
                                  ? (target->stack + target->stackSize) & ~0xFu
                                  : getRegU32(&caller, 29);
    SET_GPR_U32(&target->context, 29, stackTop);
    SET_GPR_U32(&target->context, 31, 0u);
    enqueueReady(*target);
    requestPreemptionIfHigher(*target, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

[[noreturn]] void EeScheduler::exitCurrent(bool deleteThreadRecord)
{
    assertExecutor();
    GuestThread *exiting = currentThread();
    assert(exiting != nullptr);
    const int id = exiting->id;
    const uint32_t ownedStack = deleteThreadRecord && exiting->ownsStack ? exiting->stack : 0u;
    makeDormant(*exiting);
    m_currentThreadId = 0;
    if (deleteThreadRecord && id != kMainThreadId)
    {
        m_threads.erase(id);
    }
    if (ownedStack != 0u)
    {
        m_runtime.guestFree(ownedStack);
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::terminateThread(int id, uint32_t &ownedStack, bool interruptSafe)
{
    assertExecutor();
    ownedStack = 0;
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if (target->ownsStack)
    {
        ownedStack = target->stack;
        target->ownsStack = false;
    }
    makeDormant(*target);
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::suspendThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }

    ++target->suspendCount;
    switch (target->status)
    {
    case EeThreadStatus::Running:
        target->status = EeThreadStatus::Suspended;
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
        break;
    case EeThreadStatus::Ready:
        removeReady(*target);
        target->status = EeThreadStatus::Suspended;
        break;
    case EeThreadStatus::Waiting:
        target->status = EeThreadStatus::WaitingSuspended;
        break;
    case EeThreadStatus::WaitingSuspended:
    case EeThreadStatus::Suspended:
        break;
    case EeThreadStatus::Dormant:
        break;
    }
    if (interruptSafe && m_insideInterrupt)
    {
        m_rescheduleRequested = true;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::resumeThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->suspendCount == 0)
    {
        return KE_NOT_SUSPEND;
    }
    --target->suspendCount;
    if (target->suspendCount != 0)
    {
        return KE_OK;
    }
    if (target->status == EeThreadStatus::WaitingSuspended)
    {
        target->status = EeThreadStatus::Waiting;
    }
    else if (target->status == EeThreadStatus::Suspended)
    {
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::sleepCurrent()
{
    assertExecutor();
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (self->wakeupCount != 0u)
    {
        --self->wakeupCount;
        setReturnS32(&self->activeContext(), KE_OK);
        return;
    }
    blockCurrent(EeWaitState{EeWaitReason::Sleep, std::monostate{}});
}

int EeScheduler::wakeupThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    {
        // Boot diagnostic: guest wakeups are the only way a SleepThread parks.
        static const bool schedTrace = std::getenv("PS2X_SCHED_TRACE") != nullptr;
        if (schedTrace)
        {
            static uint32_t wakeTraceCount = 0u;
            if (wakeTraceCount++ < 64u || wakeTraceCount % 512u == 0u)
            {
                std::cerr << "[sched:wake] thread=" << id
                          << " status=" << static_cast<int>(target->status)
                          << " reason=" << static_cast<int>(target->wait.reason)
                          << std::endl;
            }
        }
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if ((target->status == EeThreadStatus::Waiting || target->status == EeThreadStatus::WaitingSuspended) &&
        target->wait.reason == EeWaitReason::Sleep)
    {
        makeReady(*target, KE_OK, interruptSafe);
    }
    else
    {
        ++target->wakeupCount;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::cancelWakeup(int id)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    const int old = static_cast<int>(target->wakeupCount);
    target->wakeupCount = 0;
    publishSnapshot();
    return old;
}

int EeScheduler::changePriority(int id, int priority, bool interruptSafe, int &oldPriority)
{
    assertExecutor();
    if (priority < 1 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    oldPriority = target->currentPriority;
    if (target->status == EeThreadStatus::Ready)
    {
        removeReady(*target);
        target->currentPriority = priority;
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    else
    {
        target->currentPriority = priority;
        if (target->status == EeThreadStatus::Running)
        {
            for (int p = 0; p < target->currentPriority; ++p)
            {
                if (!m_readyQueues[p].empty())
                {
                    m_rescheduleRequested = true;
                    break;
                }
            }
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::rotateReadyQueue(int priority, bool interruptSafe)
{
    assertExecutor();
    if (priority == 0)
    {
        const GuestThread *self = currentThread();
        priority = self ? self->currentPriority : 0;
    }
    if (priority < 0 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    GuestThread *self = currentThread();
    if (self && self->currentPriority == priority)
    {
        enqueueReady(*self);
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
    }
    else
    {
        auto &queue = m_readyQueues[priority];
        if (queue.size() > 1u)
        {
            const int head = queue.front();
            queue.pop_front();
            queue.push_back(head);
        }
    }
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::releaseWait(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Waiting && target->status != EeThreadStatus::WaitingSuspended)
    {
        return KE_NOT_WAIT;
    }
    removeFromWaitObject(*target);
    makeReady(*target, KE_RELEASE_WAIT, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::transferIfRequested(bool interruptSafe)
{
    assertExecutor();
    if (interruptSafe || m_insideInterrupt || !m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId != 0)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        enqueueReady(*self, true);
        m_currentThreadId = 0;
    }
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::createSemaphore(int initCount, int maxCount, uint32_t attr, uint32_t option)
{
    assertExecutor();
    if (maxCount <= 0 || initCount < 0 || initCount > maxCount)
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextSemaphoreId, m_semaphores);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeSemaphore semaphore{};
    semaphore.id = id;
    semaphore.count = initCount;
    semaphore.maxCount = maxCount;
    semaphore.initCount = initCount;
    semaphore.attr = attr;
    semaphore.option = option;
    m_semaphores.emplace(id, std::move(semaphore));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_semaphores.find(id);
    if (it == m_semaphores.end())
    {
        return KE_UNKNOWN_SEMID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_semaphores.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return id;
}

int EeScheduler::signalSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (!object->waiters.empty())
    {
        const int waiterId = object->waiters.front();
        object->waiters.pop_front();
        GuestThread *waiter = thread(waiterId);
        assert(waiter != nullptr);
        makeReady(*waiter, id, interruptSafe);
        publishSnapshot();
        return id;
    }
    if (object->count == object->maxCount)
    {
        return KE_SEMA_OVF;
    }
    ++object->count;
    publishSnapshot();
    return id;
}

int EeScheduler::pollSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (object->count == 0)
    {
        return KE_SEMA_ZERO;
    }
    --object->count;
    publishSnapshot();
    return id;
}

void EeScheduler::waitSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), KE_UNKNOWN_SEMID);
        return;
    }
    if (object->count != 0)
    {
        --object->count;
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), id);
        publishSnapshot();
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    object->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::Semaphore, EeSemaphoreWait{id}});
}

int EeScheduler::createEventFlag(uint32_t initialBits, uint32_t attr, uint32_t option)
{
    assertExecutor();
    const int id = allocatePositiveId(m_nextEventFlagId, m_eventFlags);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeEventFlag flag{};
    flag.id = id;
    flag.attr = attr;
    flag.option = option;
    flag.initBits = initialBits;
    flag.bits = initialBits;
    m_eventFlags.emplace(id, std::move(flag));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteEventFlag(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_eventFlags.find(id);
    if (it == m_eventFlags.end())
    {
        return KE_UNKNOWN_EVFID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_eventFlags.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::setEventFlag(int id, uint32_t bits, bool interruptSafe)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits |= bits;
    finishEventWaiters(*flag, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::clearEventFlag(int id, uint32_t mask)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits &= mask;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::pollEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t &observedBits)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    if (!eventCondition(flag->bits, bits, mode))
    {
        return KE_EVF_COND;
    }
    observedBits = flag->bits;
    if ((mode & WEF_CLEAR_ALL) != 0u)
    {
        flag->bits = 0;
    }
    else if ((mode & WEF_CLEAR) != 0u)
    {
        flag->bits &= ~bits;
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::waitEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t resultAddress)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (!flag)
    {
        setReturnS32(&self->activeContext(), KE_UNKNOWN_EVFID);
        return;
    }
    if (eventCondition(flag->bits, bits, mode))
    {
        const uint32_t observed = flag->bits;
        writeGuestU32(resultAddress, observed);
        if ((mode & WEF_CLEAR_ALL) != 0u)
        {
            flag->bits = 0;
        }
        else if ((mode & WEF_CLEAR) != 0u)
        {
            flag->bits &= ~bits;
        }
        setReturnS32(&self->activeContext(), KE_OK);
        publishSnapshot();
        return;
    }
    flag->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::EventFlag,
                             EeEventFlagWait{id, bits, mode, resultAddress}});
}

int EeScheduler::setAlarm(uint16_t ticks,
                          uint32_t handler,
                          uint32_t argument,
                          uint32_t gp,
                          uint32_t sp)
{
    assertExecutor();
    if (handler == 0u || !m_runtime.hasFunction(handler))
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextAlarmId, m_alarms);
    if (id == 0)
    {
        return KE_ERROR;
    }
    m_alarms.emplace(id, EeAlarm{id, ticks, handler, argument, gp, sp});
    const uint64_t tickCount = ticks == 0u ? 1u : static_cast<uint64_t>(ticks);
    scheduleEvent(m_eeCycle + tickCount * kAlarmTickCycles,
                  std::chrono::steady_clock::now() + std::chrono::microseconds(tickCount * kAlarmTickMicroseconds),
                  EeEvent{EeEventType::Alarm, static_cast<uint32_t>(id), 0});
    {
        static const bool schedTrace = std::getenv("PS2X_SCHED_TRACE") != nullptr;
        if (schedTrace)
        {
            std::cerr << "[sched:alarm-set] id=" << id
                      << " ticks=" << ticks
                      << " handler=0x" << std::hex << handler
                      << " arg=" << std::dec << argument << std::endl;
        }
    }
    return id;
}

int EeScheduler::cancelAlarm(int id)
{
    assertExecutor();
    if (m_alarms.erase(id) == 0u)
    {
        return KE_ERROR;
    }
    {
        std::lock_guard lock(m_eventMutex);
        std::erase_if(m_deadlines, [id](const ScheduledEvent &scheduled)
                      { return scheduled.event.type == EeEventType::Alarm &&
                               scheduled.event.id == static_cast<uint32_t>(id); });
        updateNextDeadline();
    }
    return KE_OK;
}

void EeScheduler::queueInvocation(GuestInvocation invocation)
{
    assertExecutor();
    {
        // Boot diagnostic: which guest handlers run per frame and from where.
        static const bool invTrace = std::getenv("PS2X_SCHED_TRACE") != nullptr;
        if (invTrace)
        {
            static uint32_t invTraceCount = 0u;
            ++invTraceCount;
            if (invTraceCount <= 24u || (invTraceCount % 256u) == 0u)
            {
                std::cerr << "[sched:invoke] kind=" << static_cast<int>(invocation.kind)
                          << " pc=0x" << std::hex << invocation.context.pc
                          << " seq=" << std::dec << m_invocationSequence << std::endl;
            }
        }
    }
    invocation.sequence = ++m_invocationSequence;
    m_pendingInvocations.push_back(std::move(invocation));
    m_checkpointPending.store(true, std::memory_order_release);
}

[[noreturn]] void EeScheduler::invokeCurrent(GuestInvocation invocation)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    {
        static const bool invTraceCur = std::getenv("PS2X_SCHED_TRACE") != nullptr;
        if (invTraceCur)
        {
            static uint32_t invCurrentCount = 0u;
            ++invCurrentCount;
            if (invCurrentCount <= 24u || (invCurrentCount % 64u) == 0u)
            {
                std::cerr << "[sched:invoke-cur] kind=" << static_cast<int>(invocation.kind)
                          << " pc=0x" << std::hex << invocation.context.pc << std::dec
                          << " n=" << invCurrentCount << std::endl;
            }
        }
    }
    if (getRegU32(&invocation.context, 29) == 0u)
    {
        SET_GPR_U32(&invocation.context, 29, invocationStackTop());
    }
    invocation.sequence = ++m_invocationSequence;
    owner->invocations.push_back(std::move(invocation));
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

[[noreturn]] void EeScheduler::invokeCurrentSequence(std::vector<GuestInvocation> invocations)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    assert(!invocations.empty());
    for (auto it = invocations.rbegin(); it != invocations.rend(); ++it)
    {
        if (getRegU32(&it->context, 29) == 0u)
        {
            SET_GPR_U32(&it->context, 29, invocationStackTop());
        }
        it->sequence = ++m_invocationSequence;
        owner->invocations.push_back(std::move(*it));
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

bool EeScheduler::hasInvocation(GuestInvocationKind kind, uint64_t tag) const
{
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        return false;
    }
    return std::any_of(owner->invocations.begin(), owner->invocations.end(),
                       [kind, tag](const GuestInvocation &invocation)
                       {
                           return invocation.kind == kind && invocation.tag == tag;
                       });
}

uint32_t EeScheduler::invocationStackTop()
{
    assertExecutor();
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        throw std::logic_error("EE invocation stack requested without a current guest context");
    }
    const size_t depth = owner ? owner->invocations.size() : 0u;
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(owner->id)) << 32u) |
                         static_cast<uint32_t>(depth);
    const auto existing = m_invocationStackTops.find(key);
    if (existing != m_invocationStackTops.end())
    {
        return existing->second;
    }
    constexpr uint32_t kInvocationStackSize = 0x4000u;
    const uint32_t top = m_runtime.reserveAsyncCallbackStack(kInvocationStackSize, 16u);
    if (top == 0u)
    {
        throw std::runtime_error("EE invocation stack space exhausted");
    }
    m_invocationStackTops.emplace(key, top);
    return top;
}

int EeScheduler::addIrqHandler(bool dmac,                               uint32_t cause,
                               uint32_t handler,
                               bool append,
                               uint32_t argument,
                               uint32_t gp,
                               uint32_t sp)
{
    assertExecutor();
    {
        // Boot diagnostic: which interrupt handlers the guest registers.
        static const bool schedTrace = std::getenv("PS2X_SCHED_TRACE") != nullptr;
        if (schedTrace)
        {
            std::cerr << "[sched:irqadd] " << (dmac ? "dmac" : "intc")
                      << " cause=" << cause
                      << " handler=0x" << std::hex << handler
                      << " arg=" << std::dec << argument << std::endl;
        }
    }
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    int &nextId = dmac ? m_nextDmacHandlerId : m_nextIntcHandlerId;
    const int id = allocatePositiveId(nextId, handlers);
    if (id == 0)
    {
        return KE_ERROR;
    }
    int &head = dmac ? m_dmacHeadOrder : m_intcHeadOrder;
    int &tail = dmac ? m_dmacTailOrder : m_intcTailOrder;
    handlers.emplace(id,
                     EeIrqHandler{id,
                                  cause,
                                  handler,
                                  argument,
                                  gp,
                                  sp,
                                  true,
                                  append ? ++tail : --head});
    return id;
}

int EeScheduler::removeIrqHandler(bool dmac, uint32_t cause, int id)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end() && it->second.cause == cause)
    {
        handlers.erase(it);
    }
    return KE_OK;
}

int EeScheduler::setIrqHandlerEnabled(bool dmac, int id, bool enabled)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end())
    {
        it->second.enabled = enabled;
    }
    return KE_OK;
}

int EeScheduler::setIrqCauseEnabled(bool dmac, uint32_t cause, bool enabled)
{
    assertExecutor();
    if (cause < 32u)
    {
        uint32_t &mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
        if (enabled)
        {
            mask |= 1u << cause;
        }
        else
        {
            mask &= ~(1u << cause);
        }
    }
    return KE_OK;
}

void EeScheduler::dispatchIrq(bool dmac, uint32_t cause)
{
    assertExecutor();
    const uint32_t mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
    {
        // Boot diagnostic: is the DMAC/SIF1 handler actually being dispatched?
        static const bool irqTrace = std::getenv("PS2X_IRQ_TRACE") != nullptr;
        if (irqTrace && dmac)
        {
            static uint32_t dmacIrqCount = 0u;
            ++dmacIrqCount;
            if (dmacIrqCount <= 24u || (dmacIrqCount % 512u) == 0u)
            {
                std::cerr << "[irq:dmac] cause=" << cause
                          << " enabled=" << ((cause < 32u && (mask & (1u << cause)) != 0u) ? 1 : 0)
                          << " mask=0x" << std::hex << mask << std::dec
                          << " n=" << dmacIrqCount << std::endl;
            }
        }
    }
    if (cause < 32u && (mask & (1u << cause)) == 0u)
    {
        return;
    }
    const auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    std::vector<EeIrqHandler> matching;
    for (const auto &[id, handler] : handlers)
    {
        (void)id;
        if (handler.enabled && handler.cause == cause && handler.handler != 0u &&
            m_runtime.hasFunction(handler.handler))
        {
            matching.push_back(handler);
        }
    }
    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)
              { return left.order < right.order; });
    for (const EeIrqHandler &handler : matching)
    {
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Interrupt;
        invocation.context.pc = handler.handler;
        SET_GPR_U32(&invocation.context, 4, cause);
        SET_GPR_U32(&invocation.context, 5, handler.argument);
        SET_GPR_U32(&invocation.context, 28, handler.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
    }
}

void EeScheduler::setVSyncFlag(uint32_t flagAddress, uint32_t tickAddress)
{
    assertExecutor();
    m_vsyncFlagAddress = flagAddress;
    m_vsyncTickAddress = tickAddress;
    writeGuestU32(flagAddress, 0u);
    if (tickAddress != 0u)
    {
        const uint32_t physical = tickAddress & 0x1FFFFFFFu;
        if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
        {
            const uint64_t zero = 0u;
            std::memcpy(m_rdram + physical, &zero, sizeof(zero));
        }
    }
}

uint64_t EeScheduler::currentVSyncTick() const noexcept
{
    return m_vsyncTick;
}

uint32_t EeScheduler::setGsVSyncCallback(uint32_t callback, uint32_t gp, uint32_t sp)
{
    assertExecutor();
    (void)sp;
    const uint32_t previous = m_gsVSyncCallback;
    m_gsVSyncCallback = callback;
    m_gsVSyncCallbackGp = gp;
    m_gsVSyncCallbackSp = 0u;
    return previous;
}

[[noreturn]] void EeScheduler::waitVSync(uint64_t afterTick, int fixedResult, std::function<void(R5900Context &)> completion)
{
    blockCurrent(EeWaitState{
        EeWaitReason::VSync,
        EeVSyncWait{afterTick, fixedResult},
        std::move(completion)});
}

void EeScheduler::completeVSync(uint64_t tick)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status == EeThreadStatus::Waiting || candidate.status == EeThreadStatus::WaitingSuspended) &&
            candidate.wait.reason == EeWaitReason::VSync &&
            std::get<EeVSyncWait>(candidate.wait.payload).afterTick < tick)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        const EeVSyncWait wait = std::get<EeVSyncWait>(waiter->wait.payload);
        const int result = wait.fixedResult >= 0
                               ? wait.fixedResult
                               : static_cast<int>((tick - 1u) & 1u);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

void EeScheduler::completeExternalWait(uint32_t type, uint64_t token, int result)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status != EeThreadStatus::Waiting && candidate.status != EeThreadStatus::WaitingSuspended) ||
            (candidate.wait.reason != EeWaitReason::External &&
             candidate.wait.reason != EeWaitReason::Mpeg))
        {
            continue;
        }
        const auto &external = std::get<EeExternalWait>(candidate.wait.payload);
        if (external.type == type && external.token == token)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

[[noreturn]] void EeScheduler::waitExternal(EeWaitReason reason,
                                            uint32_t type,
                                            uint64_t token,
                                            std::function<void(R5900Context &)> completion)
{
    EeWaitState wait{reason, EeExternalWait{type, token}, std::move(completion)};
    blockCurrent(std::move(wait));
}

GuestThread *EeScheduler::thread(int id)
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

const GuestThread *EeScheduler::thread(int id) const
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

EeSemaphore *EeScheduler::semaphore(int id)
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

const EeSemaphore *EeScheduler::semaphore(int id) const
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

EeEventFlag *EeScheduler::eventFlag(int id)
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

const EeEventFlag *EeScheduler::eventFlag(int id) const
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

GuestThread *EeScheduler::currentThread()
{
    return thread(m_currentThreadId);
}

const GuestThread *EeScheduler::currentThread() const
{
    return thread(m_currentThreadId);
}

int EeScheduler::currentThreadId() const noexcept
{
    return m_currentThreadId;
}

R5900Context *EeScheduler::currentContext()
{
    GuestThread *self = currentThread();
    return self ? &self->activeContext() : nullptr;
}

uint8_t *EeScheduler::rdram() const noexcept
{
    return m_rdram;
}

void EeScheduler::bindMainContextForSyscall(R5900Context &ctx, uint8_t *rdram)
{
    if (m_executorThread == std::thread::id{})
    {
        reset(rdram, ctx);
        GuestThread *main = selectReady();
        assert(main != nullptr);
        makeRunning(*main);
        return;
    }
    assertExecutor();
    m_rdram = rdram;
    if (m_currentThreadId == 0)
    {
        GuestThread *main = thread(kMainThreadId);
        assert(main != nullptr);
        assert(main->status == EeThreadStatus::Ready);
        removeReady(*main);
        makeRunning(*main);
    }
}

EeKernelSnapshot EeScheduler::snapshot() const
{
    std::lock_guard lock(m_snapshotMutex);
    return m_snapshot;
}

void EeScheduler::publishSnapshot()
{
    EeKernelSnapshot next{};
    next.sequence = ++m_snapshotSequence;
    next.eeCycle = m_eeCycle;
    next.sliceEndCycle = m_sliceEndCycle;
    next.nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    next.runningThreadId = m_currentThreadId;
    next.threads.reserve(m_threads.size());
    for (const auto &[id, item] : m_threads)
    {
        if (id < 0)
        {
            continue;
        }
        EeThreadSnapshot snapshot{};
        snapshot.id = id;
        const R5900Context &context = item.activeContext();
        snapshot.pc = context.pc;
        snapshot.ra = getRegU32(&context, 31);
        snapshot.sp = getRegU32(&context, 29);
        snapshot.contextGp = getRegU32(&context, 28);
        snapshot.entry = item.entry;
        snapshot.stack = item.stack;
        snapshot.stackSize = item.stackSize;
        snapshot.gp = item.gp;
        snapshot.initialPriority = item.initialPriority;
        snapshot.currentPriority = item.currentPriority;
        snapshot.status = item.status;
        snapshot.waitReason = item.wait.reason;
        snapshot.waitId = waitObjectId(item.wait);
        snapshot.suspendCount = item.suspendCount;
        snapshot.wakeupCount = item.wakeupCount;
        snapshot.invocationDepth = static_cast<uint32_t>(item.invocations.size());
        next.threads.push_back(snapshot);
    }
    std::sort(next.threads.begin(), next.threads.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.semaphores.reserve(m_semaphores.size());
    for (const auto &[id, item] : m_semaphores)
    {
        next.semaphores.push_back(EeSemaphoreSnapshot{id,
                                                      item.count,
                                                      item.maxCount,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.semaphores.begin(), next.semaphores.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.eventFlags.reserve(m_eventFlags.size());
    for (const auto &[id, item] : m_eventFlags)
    {
        next.eventFlags.push_back(EeEventFlagSnapshot{id,
                                                      item.bits,
                                                      item.initBits,
                                                      item.attr,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.eventFlags.begin(), next.eventFlags.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    {
        std::lock_guard lock(m_snapshotMutex);
        m_snapshot = std::move(next);
    }
}

void EeScheduler::assertExecutor() const
{
    assert(m_executorThread == std::this_thread::get_id());
}

int EeScheduler::allocateThreadId()
{
    for (int attempts = 0; attempts <= kLastThreadId - kFirstThreadId; ++attempts)
    {
        const int candidate = m_nextThreadId;
        m_nextThreadId = candidate == kLastThreadId ? kFirstThreadId : candidate + 1;
        if (!m_threads.contains(candidate))
        {
            return candidate;
        }
    }
    return 0;
}

GuestThread &EeScheduler::acquireInvocationThread()
{
    for (auto &[id, candidate] : m_threads)
    {
        if (id < 0 && candidate.status == EeThreadStatus::Dormant && candidate.invocations.empty())
        {
            return candidate;
        }
    }

    GuestThread dispatcher{};
    dispatcher.id = m_nextInvocationThreadId--;
    dispatcher.initialPriority = 0;
    dispatcher.currentPriority = 0;
    dispatcher.status = EeThreadStatus::Dormant;
    return m_threads.emplace(dispatcher.id, std::move(dispatcher)).first->second;
}

void EeScheduler::enqueueReady(GuestThread &item, bool front)
{
    assert(item.currentPriority >= 0 && item.currentPriority < kPriorityCount);
    item.status = EeThreadStatus::Ready;
    auto &queue = m_readyQueues[item.currentPriority];
    if (front)
    {
        queue.push_front(item.id);
    }
    else
    {
        queue.push_back(item.id);
    }
}

void EeScheduler::removeReady(GuestThread &item)
{
    if (item.status != EeThreadStatus::Ready)
    {
        return;
    }
    auto &queue = m_readyQueues[item.currentPriority];
    auto it = std::find(queue.begin(), queue.end(), item.id);
    assert(it != queue.end());
    queue.erase(it);
}

GuestThread *EeScheduler::selectReady()
{
    for (auto &queue : m_readyQueues)
    {
        if (queue.empty())
        {
            continue;
        }
        const int id = queue.front();
        queue.pop_front();
        GuestThread *selected = thread(id);
        assert(selected != nullptr);
        assert(selected->status == EeThreadStatus::Ready);
        return selected;
    }
    return nullptr;
}

void EeScheduler::makeRunning(GuestThread &item)
{
    assert(m_currentThreadId == 0);
    assert(item.status == EeThreadStatus::Ready);
    item.status = EeThreadStatus::Running;
    m_currentThreadId = item.id;
    renewTimeSlice();
}

void EeScheduler::makeDormant(GuestThread &item)
{
    removeReady(item);
    removeFromWaitObject(item);
    item.status = EeThreadStatus::Dormant;
    item.wait = {};
    item.resumeCompletion = {};
    item.suspendCount = 0;
    item.wakeupCount = 0;
    item.invocations.clear();
}

void EeScheduler::removeFromWaitObject(GuestThread &item)
{
    const int id = item.id;
    if (item.wait.reason == EeWaitReason::Semaphore)
    {
        const int objectId = std::get<EeSemaphoreWait>(item.wait.payload).id;
        if (EeSemaphore *object = semaphore(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    else if (item.wait.reason == EeWaitReason::EventFlag)
    {
        const int objectId = std::get<EeEventFlagWait>(item.wait.payload).id;
        if (EeEventFlag *object = eventFlag(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    item.wait = {};
}

void EeScheduler::blockCurrent(EeWaitState wait)
{
    GuestThread *self = currentThread();
    assert(self != nullptr);
    {
        // Boot diagnostic: which threads park and on what, straight from the
        // scheduler (authoritative, unlike guest register probes).
        static const bool schedTrace = std::getenv("PS2X_SCHED_TRACE") != nullptr;
        if (schedTrace)
        {
            static uint32_t blockTraceCount = 0u;
            if (blockTraceCount++ < 64u || blockTraceCount % 512u == 0u)
            {
                uint32_t waitObject = 0u;
                if (const auto *semaphore = std::get_if<EeSemaphoreWait>(&wait.payload))
                    waitObject = static_cast<uint32_t>(semaphore->id);
                else if (const auto *eventFlag = std::get_if<EeEventFlagWait>(&wait.payload))
                    waitObject = static_cast<uint32_t>(eventFlag->id);
                std::cerr << "[sched:block] thread=" << self->id
                          << " reason=" << static_cast<int>(wait.reason)
                          << " obj=" << waitObject
                          << " pc=0x" << std::hex << self->activeContext().pc
                          << std::dec << std::endl;
            }
        }
    }
    self->wait = std::move(wait);
    self->status = self->suspendCount == 0 ? EeThreadStatus::Waiting : EeThreadStatus::WaitingSuspended;
    m_currentThreadId = 0;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

void EeScheduler::makeReady(GuestThread &item, int result, bool interruptSafe)
{
    auto completion = std::move(item.wait.completion);
    item.wait = {};
    setReturnS32(&item.activeContext(), result);
    item.resumeCompletion = std::move(completion);
    if (item.suspendCount != 0)
    {
        item.status = EeThreadStatus::Suspended;
        return;
    }
    enqueueReady(item);
    requestPreemptionIfHigher(item, interruptSafe);
}

void EeScheduler::requestPreemptionIfHigher(const GuestThread &readyThread, bool interruptSafe)
{
    const GuestThread *running = currentThread();
    if (!running || readyThread.currentPriority >= running->currentPriority)
    {
        return;
    }
    m_rescheduleRequested = true;
    if (interruptSafe || m_insideInterrupt)
    {
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

void EeScheduler::applyPendingPreemption()
{
    if (!m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId == 0)
    {
        m_rescheduleRequested = false;
        m_timeSliceExpired = false;
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    enqueueReady(*self, !m_timeSliceExpired);
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
}

// Whether anything needs m_eventMutex, answered from the atomics alone: the
// dispatch loop asks on every turn and the answer is almost always no.
bool EeScheduler::hasPendingEventWork() const noexcept
{
    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    return m_checkpointPending.load(std::memory_order_acquire) ||
           m_stopRequested.load(std::memory_order_acquire) ||
           m_pendingEeTimerInterrupts != 0u ||
           nextEventCycle == 0u || m_eeCycle >= nextEventCycle;
}

void EeScheduler::processPendingEvents()
{
    assertExecutor();
    if (!hasPendingEventWork())
    {
        applyPendingPreemption();
        return;
    }
    processDueDeadlines();
    const uint32_t timerInterrupts = m_pendingEeTimerInterrupts;
    m_pendingEeTimerInterrupts = 0u;
    for (uint32_t timer = 0u; timer < 4u; ++timer)
    {
        if ((timerInterrupts & (1u << timer)) != 0u)
        {
            dispatchIrq(false, 9u + timer);
        }
    }
    std::deque<EeEvent> pending;
    {
        std::lock_guard lock(m_eventMutex);
        pending.swap(m_events);
    }
    for (const EeEvent &event : pending)
    {
        processEvent(event);
    }

    {
        std::lock_guard lock(m_eventMutex);
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        const bool cycleEventDue = nextEventCycle != 0u && m_eeCycle >= nextEventCycle;
        const bool pendingWork = !m_events.empty() || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);
        m_checkpointPending.store(pendingWork, std::memory_order_release);
    }
    applyPendingPreemption();
}

void EeScheduler::processDueDeadlines()
{
    for (;;)
    {
        std::vector<ScheduledEvent> due;
        std::chrono::steady_clock::time_point pacingDeadline{};
        {
            std::unique_lock lock(m_eventMutex);
            const auto now = std::chrono::steady_clock::now();
            for (const ScheduledEvent &item : m_deadlines)
            {
                if (item.deadlineCycle <= m_eeCycle &&
                    (pacingDeadline == std::chrono::steady_clock::time_point{} ||
                     item.hostDeadline < pacingDeadline))
                {
                    pacingDeadline = item.hostDeadline;
                }
            }

            if (pacingDeadline == std::chrono::steady_clock::time_point{})
            {
                updateNextDeadline();
                return;
            }

            if (now < pacingDeadline)
            {
                m_eventCv.wait_until(lock, pacingDeadline, [this]()
                                     { return !m_events.empty() ||
                                              m_stopRequested.load(std::memory_order_acquire); });
                if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
                {
                    updateNextDeadline();
                    return;
                }
            }

            const auto pacedNow = std::chrono::steady_clock::now();
            auto firstFuture = std::partition(m_deadlines.begin(), m_deadlines.end(),
                                              [this, pacedNow](const ScheduledEvent &item)
                                              { return item.deadlineCycle <= m_eeCycle &&
                                                       item.hostDeadline <= pacedNow; });
            due.insert(due.end(),
                       std::make_move_iterator(m_deadlines.begin()),
                       std::make_move_iterator(firstFuture));
            m_deadlines.erase(m_deadlines.begin(), firstFuture);
            updateNextDeadline();
        }

        std::sort(due.begin(), due.end(), [](const ScheduledEvent &left, const ScheduledEvent &right)
                  {
                      if (left.deadlineCycle != right.deadlineCycle)
                      {
                          return left.deadlineCycle < right.deadlineCycle;
                      }
                      if (left.event.type != right.event.type)
                      {
                          return left.event.type < right.event.type;
                      }
                      if (left.event.id != right.event.id)
                      {
                          return left.event.id < right.event.id;
                      }
                      return left.sequence < right.sequence; });

        if (due.empty())
        {
            return;
        }

        for (ScheduledEvent &scheduled : due)
        {
            if (scheduled.event.type == EeEventType::VBlankStart)
            {
                scheduleEvent(scheduled.deadlineCycle + kVBlankDurationCycles,
                              scheduled.hostDeadline + kVBlankDuration,
                              EeEvent{EeEventType::VBlankEnd, 0, m_vsyncTick + 1u});
                scheduleEvent(scheduled.deadlineCycle + kVBlankPeriodCycles,
                              ps2_vblank::nextHostDeadline(scheduled.hostDeadline,
                                                           std::chrono::steady_clock::now(),
                                                           kVBlankPeriod),
                              EeEvent{EeEventType::VBlankStart, 0, 0});
            }
            processEvent(scheduled.event);
        }
    }
}

void EeScheduler::processEvent(const EeEvent &event)
{
    switch (event.type)
    {
    case EeEventType::Stop:
        requestStop();
        break;
    case EeEventType::VBlankStart:
        ++m_vsyncTick;
        // EXPERIMENT: the engine creates a VIF1 worker (entry 0x3A0100) that
        // resets/programs VIF1 and feeds its FIFO, then sleeps forever because
        // nothing wakes it. Wake it once so the VIF1 channel gets its first
        // command stream; remove if the real wakeup is found.
        {
            static const bool wakeVif1WorkerEnabled = []()
            {
                const char *raw = std::getenv("PS2X_WAKE_VIF1_WORKER");
                return raw != nullptr && *raw != '\0' && *raw != '0';
            }();
            static bool vif1WorkerWoken = false;
            if (wakeVif1WorkerEnabled && !vif1WorkerWoken)
            {
                for (auto &entry : m_threads)
                {
                    if (entry.second.entry == 0x3A0100u)
                    {
                        const int wakeResult = wakeupThread(entry.first, false);
                        {
                            static uint32_t wakeProbeCount = 0u;
                            if (wakeProbeCount++ < 8u)
                                std::cerr << "[vif1wake] id=" << entry.first
                                          << " entry=0x" << std::hex << entry.second.entry
                                          << std::dec << " result=" << wakeResult
                                          << " status=" << static_cast<int>(entry.second.status) << std::endl;
                        }
                        if (wakeResult == KE_OK)
                            vif1WorkerWoken = true;
                        break;
                    }
                }
            }
        }
        m_runtime.memory().gs().vsyncTick.store(m_vsyncTick, std::memory_order_release);
        if ((m_vsyncTick & 1u) != 0u)
        {
            m_runtime.memory().gs().csr.fetch_or(0x2000ull, std::memory_order_acq_rel);
        }
        else
        {
            m_runtime.memory().gs().csr.fetch_and(~0x2000ull, std::memory_order_acq_rel);
        }
        writeGuestU32(m_vsyncFlagAddress, 1u);
        if (m_vsyncTickAddress != 0u)
        {
            const uint32_t physical = m_vsyncTickAddress & 0x1FFFFFFFu;
            if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
            {
                std::memcpy(m_rdram + physical, &m_vsyncTick, sizeof(m_vsyncTick));
            }
        }
        m_vsyncFlagAddress = 0u;
        m_vsyncTickAddress = 0u;
        completeVSync(m_vsyncTick);
        if (m_gsVSyncCallback != 0u && m_runtime.hasFunction(m_gsVSyncCallback))
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::GsCallback;
            invocation.context.pc = m_gsVSyncCallback;
            SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(m_vsyncTick));
            SET_GPR_U32(&invocation.context, 28, m_gsVSyncCallbackGp);
            SET_GPR_U32(&invocation.context, 29, m_gsVSyncCallbackSp);
            SET_GPR_U32(&invocation.context, 31, 0u);
            queueInvocation(std::move(invocation));
        }
        dispatchIrq(false, 2u);
        break;
    case EeEventType::ExternalWake:
        completeExternalWait(event.id, event.value, KE_OK);
        break;
    case EeEventType::VBlankEnd:
        dispatchIrq(false, 3u);
        break;
    case EeEventType::Dmac:
        break;
    case EeEventType::Alarm:
    {
        auto it = m_alarms.find(static_cast<int>(event.id));
        if (it == m_alarms.end())
        {
            break;
        }
        const EeAlarm alarm = it->second;
        m_alarms.erase(it);
        {
            static const bool schedTrace = std::getenv("PS2X_SCHED_TRACE") != nullptr;
            if (schedTrace)
            {
                std::cerr << "[sched:alarm-fire] id=" << alarm.id
                          << " handler=0x" << std::hex << alarm.handler
                          << " arg=" << std::dec << alarm.argument << std::endl;
            }
        }
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Alarm;
        invocation.context.pc = alarm.handler;
        SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(alarm.id));
        SET_GPR_U32(&invocation.context, 5, static_cast<uint32_t>(alarm.ticks));
        SET_GPR_U32(&invocation.context, 6, alarm.argument);
        SET_GPR_U32(&invocation.context, 28, alarm.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
        break;
    }
    }
}

void EeScheduler::finishEventWaiters(EeEventFlag &flag, bool interruptSafe)
{
    for (auto it = flag.waiters.begin(); it != flag.waiters.end();)
    {
        GuestThread *waiter = thread(*it);
        assert(waiter != nullptr);
        const EeEventFlagWait wait = std::get<EeEventFlagWait>(waiter->wait.payload);
        if (!eventCondition(flag.bits, wait.bits, wait.mode))
        {
            ++it;
            continue;
        }
        const uint32_t observed = flag.bits;
        writeGuestU32(wait.resultAddress, observed);
        if ((wait.mode & WEF_CLEAR_ALL) != 0u)
        {
            flag.bits = 0;
        }
        else if ((wait.mode & WEF_CLEAR) != 0u)
        {
            flag.bits &= ~wait.bits;
        }
        it = flag.waiters.erase(it);
        makeReady(*waiter, KE_OK, interruptSafe);
    }
}

bool EeScheduler::eventCondition(uint32_t current, uint32_t requested, uint32_t mode)
{
    return (mode & WEF_OR) != 0u ? (current & requested) != 0u
                                 : (current & requested) == requested;
}

int EeScheduler::waitObjectId(const EeWaitState &wait)
{
    switch (wait.reason)
    {
    case EeWaitReason::Semaphore:
        return std::get<EeSemaphoreWait>(wait.payload).id;
    case EeWaitReason::EventFlag:
        return std::get<EeEventFlagWait>(wait.payload).id;
    default:
        return 0;
    }
}

void EeScheduler::writeGuestU32(uint32_t address, uint32_t value)
{
    if (address == 0u)
    {
        return;
    }
    const uint32_t physical = address & 0x1FFFFFFFu;
    if (!m_rdram || physical > PS2_RAM_SIZE - sizeof(value))
    {
        return;
    }
    std::memcpy(m_rdram + physical, &value, sizeof(value));
}

void EeScheduler::waitForEvent()
{
    std::unique_lock lock(m_eventMutex);
    if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t timerCycles = m_runtime.memory().cyclesUntilNextEeTimerInterrupt();
    const bool hasTimerDeadline = timerCycles != std::numeric_limits<uint64_t>::max();
    if (m_deadlines.empty() && !hasTimerDeadline)
    {
        m_eventCv.wait(lock, [this]()
                       { return !m_events.empty() || m_stopRequested.load(std::memory_order_acquire); });
        return;
    }

    uint64_t deadlineCycle = 0u;
    auto hostDeadline = std::chrono::steady_clock::time_point::max();
    if (!m_deadlines.empty())
    {
        const auto next = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                           [](const ScheduledEvent &left, const ScheduledEvent &right)
                                           {
                                               if (left.deadlineCycle != right.deadlineCycle)
                                               {
                                                   return left.deadlineCycle < right.deadlineCycle;
                                               }
                                               return left.sequence < right.sequence;
                                           });
        deadlineCycle = next->deadlineCycle;
        hostDeadline = next->hostDeadline;
    }
    if (hasTimerDeadline)
    {
        const auto timerHostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles);
        if (timerHostDeadline < hostDeadline)
        {
            deadlineCycle = m_eeCycle + timerCycles;
            hostDeadline = timerHostDeadline;
        }
    }

    const bool signaled = m_eventCv.wait_until(lock, hostDeadline, [this]()
                                               { return !m_events.empty() ||
                                                        m_stopRequested.load(std::memory_order_acquire); });
    if (!signaled)
    {
        const uint64_t elapsed = deadlineCycle > m_eeCycle ? deadlineCycle - m_eeCycle : 0u;
        lock.unlock();
        uint64_t remaining = elapsed;
        while (remaining > 0u)
        {
            const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, std::numeric_limits<uint32_t>::max()));
            accountCycles(step);
            remaining -= step;
        }
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

void EeScheduler::scheduleEvent(uint64_t deadlineCycle,
                                std::chrono::steady_clock::time_point hostDeadline,
                                EeEvent event)
{
    {
        std::lock_guard lock(m_eventMutex);
        m_deadlines.push_back(ScheduledEvent{deadlineCycle, hostDeadline, event, ++m_eventSequence});
        updateNextDeadline();
    }
    m_eventCv.notify_one();
}

void EeScheduler::updateNextDeadline()
{
    if (m_deadlines.empty())
    {
        m_nextDeadlineCycle.store(0u, std::memory_order_release);
        return;
    }
    const auto it = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                     [](const ScheduledEvent &left, const ScheduledEvent &right)
                                     {
                                         if (left.deadlineCycle != right.deadlineCycle)
                                         {
                                             return left.deadlineCycle < right.deadlineCycle;
                                         }
                                         return left.sequence < right.sequence;
                                     });
    m_nextDeadlineCycle.store(it->deadlineCycle, std::memory_order_release);
}

bool EeScheduler::hasReadyAtOrAbovePriority(int priority) const
{
    const int last = std::clamp(priority, 0, kPriorityCount - 1);
    for (int p = 0; p <= last; ++p)
    {
        if (!m_readyQueues[static_cast<size_t>(p)].empty())
        {
            return true;
        }
    }
    return false;
}

void EeScheduler::renewTimeSlice()
{
    m_sliceEndCycle = m_eeCycle + kDefaultTimeSliceCycles;
    m_timeSliceExpired = false;
}

void EeScheduler::copyMainContextToRuntime()
{
    const GuestThread *main = thread(kMainThreadId);
    if (main)
    {
        m_runtime.m_cpuContext = main->context;
    }
}

void EeScheduler::publishDebugContext(const R5900Context &context)
{
    m_runtime.m_debugPc.store(context.pc, std::memory_order_relaxed);
    m_runtime.m_debugRa.store(getRegU32(&context, 31), std::memory_order_relaxed);
    m_runtime.m_debugSp.store(getRegU32(&context, 29), std::memory_order_relaxed);
    m_runtime.m_debugGp.store(getRegU32(&context, 28), std::memory_order_relaxed);
}

void EeScheduler::publishIdleDebugContext()
{
    // Temporary IRQ/RPC/alarm invocations deliberately return to PC=0. Once
    // the scheduler is idle, show a real EE thread context instead of leaving
    // the debugger pinned to that completed dispatcher frame.
    const GuestThread *selected = thread(kMainThreadId);
    if (!selected)
    {
        for (const auto &[id, candidate] : m_threads)
        {
            if (id > 0 && candidate.status != EeThreadStatus::Dormant)
            {
                selected = &candidate;
                break;
            }
        }
    }

    if (selected)
    {
        publishDebugContext(selected->activeContext());
    }
}

namespace
{
    constexpr char kSaveStateMagic[8] = {'P', 'S', '2', 'S', 'A', 'V', '0', '1'};
    constexpr uint32_t kSaveStateVersion = 1u;
    constexpr size_t kIopRamBytes = 2u * 1024u * 1024u;

    template <typename T>
    bool writePod(std::ostream &out, const T &value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        out.write(reinterpret_cast<const char *>(&value), sizeof(T));
        return out.good();
    }

    template <typename T>
    bool readPod(std::istream &in, T &value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        in.read(reinterpret_cast<char *>(&value), sizeof(T));
        return in.good();
    }

    bool writeBytes(std::ostream &out, const void *ptr, size_t size)
    {
        if (size == 0u)
        {
            return true;
        }
        if (!ptr)
        {
            return false;
        }
        out.write(reinterpret_cast<const char *>(ptr), static_cast<std::streamsize>(size));
        return out.good();
    }

    bool readBytes(std::istream &in, void *ptr, size_t size)
    {
        if (size == 0u)
        {
            return true;
        }
        if (!ptr)
        {
            return false;
        }
        in.read(reinterpret_cast<char *>(ptr), static_cast<std::streamsize>(size));
        return in.good();
    }
}

void EeScheduler::requestSaveState(const std::string &path)
{
    {
        std::lock_guard<std::mutex> lock(m_stateIoMutex);
        m_pendingSavePath = path;
        m_stateIoPending.store(true, std::memory_order_release);
    }
    m_checkpointPending.store(true, std::memory_order_release);
    m_eventCv.notify_all();
}

void EeScheduler::requestLoadState(const std::string &path)
{
    {
        std::lock_guard<std::mutex> lock(m_stateIoMutex);
        m_pendingLoadPath = path;
        m_stateIoPending.store(true, std::memory_order_release);
    }
    m_checkpointPending.store(true, std::memory_order_release);
    m_eventCv.notify_all();
}

bool EeScheduler::consumeStateBanner(std::string &outMessage, bool &outIsError)
{
    std::lock_guard<std::mutex> lock(m_stateIoMutex);
    if (!m_stateBannerPending)
    {
        return false;
    }
    outMessage = std::move(m_stateBannerMessage);
    outIsError = m_stateBannerError;
    m_stateBannerPending = false;
    return true;
}

void EeScheduler::setStateBanner(std::string message, bool isError)
{
    std::lock_guard<std::mutex> lock(m_stateIoMutex);
    m_stateBannerMessage = std::move(message);
    m_stateBannerError = isError;
    m_stateBannerPending = true;
}

void EeScheduler::processPendingStateIo()
{
    std::string loadPath;
    std::string savePath;
    {
        std::lock_guard<std::mutex> lock(m_stateIoMutex);
        if (!m_pendingLoadPath.empty())
        {
            loadPath = std::move(m_pendingLoadPath);
            m_pendingLoadPath.clear();
            m_pendingSavePath.clear();
            m_stateIoPending.store(false, std::memory_order_release);
        }
        else if (!m_pendingSavePath.empty())
        {
            GuestThread *cur = currentThread();
            const bool cleanBoundary = m_pendingInvocations.empty() &&
                                       (cur == nullptr || (cur->invocations.empty() && !cur->resumeCompletion));
            if (!cleanBoundary)
            {
                return;
            }
            savePath = std::move(m_pendingSavePath);
            m_pendingSavePath.clear();
            m_stateIoPending.store(false, std::memory_order_release);
        }
        else
        {
            m_stateIoPending.store(false, std::memory_order_release);
            return;
        }
    }

    if (!loadPath.empty())
    {
        if (performLoadState(loadPath))
        {
            setStateBanner("State loaded: " + loadPath, false);
        }
        else
        {
            setStateBanner("Load failed: " + loadPath, true);
        }
        return;
    }

    if (!savePath.empty())
    {
        if (performSaveState(savePath))
        {
            setStateBanner("State saved: " + savePath, false);
        }
        else
        {
            setStateBanner("Save failed: " + savePath, true);
        }
    }
}

bool EeScheduler::performSaveState(const std::string &path)
{
    const std::string tmpPath = path + ".tmp";
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
    {
        std::cerr << "[savestate] failed to open for write: " << tmpPath << std::endl;
        return false;
    }

    if (!writeBytes(out, kSaveStateMagic, sizeof(kSaveStateMagic)) ||
        !writePod(out, kSaveStateVersion))
    {
        return false;
    }

    // 1. PS2Memory
    PS2Memory &mem = m_runtime.m_memory;
    mem.syncVu1Worker();
    if (!writeBytes(out, mem.m_rdram, PS2_RAM_SIZE) ||
        !writeBytes(out, mem.m_scratchpad, PS2_SCRATCHPAD_SIZE) ||
        !writeBytes(out, mem.iop_ram, kIopRamBytes) ||
        !writeBytes(out, mem.m_gsVRAM, PS2_GS_VRAM_SIZE) ||
        !writeBytes(out, mem.m_vu0Code, PS2_VU0_CODE_SIZE) ||
        !writeBytes(out, mem.m_vu0Data, PS2_VU0_DATA_SIZE) ||
        !writeBytes(out, mem.m_vu1Code, PS2_VU1_CODE_SIZE) ||
        !writeBytes(out, mem.m_vu1Data, PS2_VU1_DATA_SIZE) ||
        !writePod(out, mem.gs_regs) ||
        !writePod(out, mem.vif0_regs) ||
        !writePod(out, mem.vif1_regs) ||
        !writePod(out, mem.dma_regs) ||
        !writePod(out, mem.m_eeTimers) ||
        !writePod(out, mem.m_path3Masked) ||
        !writePod(out, mem.m_vif1PendingPath2ImageQwc) ||
        !writePod(out, mem.m_vif1PendingPath2DirectHl) ||
        !writePod(out, mem.m_seenGifCopy))
    {
        return false;
    }

    const uint32_t ioRegCount = static_cast<uint32_t>(mem.m_ioRegisters.size());
    if (!writePod(out, ioRegCount))
        return false;
    for (const auto &[k, v] : mem.m_ioRegisters)
    {
        if (!writePod(out, k) || !writePod(out, v))
            return false;
    }

    // 2. PS2Runtime
    if (!writePod(out, m_runtime.m_cpuContext))
        return false;
    {
        std::lock_guard<std::mutex> lock(m_runtime.m_dbcPad2Mutex);
        const uint32_t sockCount = static_cast<uint32_t>(m_runtime.m_dbcPad2Sockets.size());
        if (!writePod(out, sockCount))
            return false;
        for (const auto &s : m_runtime.m_dbcPad2Sockets)
        {
            if (!writePod(out, s))
                return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_runtime.m_guestHeapMutex);
        if (!writePod(out, m_runtime.m_guestHeapBase) ||
            !writePod(out, m_runtime.m_guestHeapEnd) ||
            !writePod(out, m_runtime.m_guestHeapLimit) ||
            !writePod(out, m_runtime.m_guestHeapSuggestedBase) ||
            !writePod(out, m_runtime.m_guestHeapConfigured))
        {
            return false;
        }
        const uint32_t blockCount = static_cast<uint32_t>(m_runtime.m_guestHeapBlocks.size());
        if (!writePod(out, blockCount))
            return false;
        for (const auto &b : m_runtime.m_guestHeapBlocks)
        {
            if (!writePod(out, b))
                return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_runtime.m_eeKernelStateMutex);
        const uint32_t ovCount = static_cast<uint32_t>(m_runtime.m_eeSyscallOverrides.size());
        if (!writePod(out, ovCount))
            return false;
        for (const auto &[k, v] : m_runtime.m_eeSyscallOverrides)
        {
            if (!writePod(out, k) || !writePod(out, v))
                return false;
        }
        const uint32_t mirrorCount = static_cast<uint32_t>(m_runtime.m_eeSyscallMirrorAddresses.size());
        if (!writePod(out, mirrorCount))
            return false;
        for (uint32_t addr : m_runtime.m_eeSyscallMirrorAddresses)
        {
            if (!writePod(out, addr))
                return false;
        }
    }

    // 3. EeScheduler
    for (size_t p = 0; p < kPriorityCount; ++p)
    {
        const uint32_t qCount = static_cast<uint32_t>(m_readyQueues[p].size());
        if (!writePod(out, qCount))
            return false;
        for (int tid : m_readyQueues[p])
        {
            if (!writePod(out, tid))
                return false;
        }
    }

    const uint32_t threadCount = static_cast<uint32_t>(m_threads.size());
    if (!writePod(out, threadCount))
        return false;
    for (const auto &[tid, t] : m_threads)
    {
        if (!writePod(out, tid) ||
            !writePod(out, t.id) ||
            !writePod(out, t.context) ||
            !writePod(out, t.entry) ||
            !writePod(out, t.stack) ||
            !writePod(out, t.stackSize) ||
            !writePod(out, t.gp) ||
            !writePod(out, t.attr) ||
            !writePod(out, t.option) ||
            !writePod(out, t.arg) ||
            !writePod(out, t.initialPriority) ||
            !writePod(out, t.currentPriority) ||
            !writePod(out, t.status) ||
            !writePod(out, t.suspendCount) ||
            !writePod(out, t.wakeupCount) ||
            !writePod(out, t.ownsStack) ||
            !writePod(out, t.tlsBase) ||
            !writePod(out, t.wait.reason))
        {
            return false;
        }
        const uint32_t payloadIdx = static_cast<uint32_t>(t.wait.payload.index());
        if (!writePod(out, payloadIdx))
            return false;
        switch (payloadIdx)
        {
        case 0u:
            break;
        case 1u:
            if (!writePod(out, std::get<1>(t.wait.payload)))
                return false;
            break;
        case 2u:
            if (!writePod(out, std::get<2>(t.wait.payload)))
                return false;
            break;
        case 3u:
            if (!writePod(out, std::get<3>(t.wait.payload)))
                return false;
            break;
        case 4u:
            if (!writePod(out, std::get<4>(t.wait.payload)))
                return false;
            break;
        default:
            return false;
        }
    }

    const uint32_t semaCount = static_cast<uint32_t>(m_semaphores.size());
    if (!writePod(out, semaCount))
        return false;
    for (const auto &[sid, s] : m_semaphores)
    {
        if (!writePod(out, sid) || !writePod(out, s.id) || !writePod(out, s.count) ||
            !writePod(out, s.maxCount) || !writePod(out, s.initCount) ||
            !writePod(out, s.attr) || !writePod(out, s.option))
        {
            return false;
        }
        const uint32_t wCount = static_cast<uint32_t>(s.waiters.size());
        if (!writePod(out, wCount))
            return false;
        for (int w : s.waiters)
        {
            if (!writePod(out, w))
                return false;
        }
    }

    const uint32_t evfCount = static_cast<uint32_t>(m_eventFlags.size());
    if (!writePod(out, evfCount))
        return false;
    for (const auto &[eid, e] : m_eventFlags)
    {
        if (!writePod(out, eid) || !writePod(out, e.id) || !writePod(out, e.attr) ||
            !writePod(out, e.option) || !writePod(out, e.initBits) || !writePod(out, e.bits))
        {
            return false;
        }
        const uint32_t wCount = static_cast<uint32_t>(e.waiters.size());
        if (!writePod(out, wCount))
            return false;
        for (int w : e.waiters)
        {
            if (!writePod(out, w))
                return false;
        }
    }

    const uint32_t alarmCount = static_cast<uint32_t>(m_alarms.size());
    if (!writePod(out, alarmCount))
        return false;
    for (const auto &[aid, a] : m_alarms)
    {
        if (!writePod(out, aid) || !writePod(out, a))
            return false;
    }

    const uint32_t intcCount = static_cast<uint32_t>(m_intcHandlers.size());
    if (!writePod(out, intcCount))
        return false;
    for (const auto &[hid, h] : m_intcHandlers)
    {
        if (!writePod(out, hid) || !writePod(out, h))
            return false;
    }

    const uint32_t dmacCount = static_cast<uint32_t>(m_dmacHandlers.size());
    if (!writePod(out, dmacCount))
        return false;
    for (const auto &[hid, h] : m_dmacHandlers)
    {
        if (!writePod(out, hid) || !writePod(out, h))
            return false;
    }

    if (!writePod(out, m_nextThreadId) ||
        !writePod(out, m_nextInvocationThreadId) ||
        !writePod(out, m_nextSemaphoreId) ||
        !writePod(out, m_nextEventFlagId) ||
        !writePod(out, m_nextAlarmId) ||
        !writePod(out, m_nextIntcHandlerId) ||
        !writePod(out, m_nextDmacHandlerId) ||
        !writePod(out, m_intcHeadOrder) ||
        !writePod(out, m_intcTailOrder) ||
        !writePod(out, m_dmacHeadOrder) ||
        !writePod(out, m_dmacTailOrder) ||
        !writePod(out, m_enabledIntcMask) ||
        !writePod(out, m_enabledDmacMask) ||
        !writePod(out, m_currentThreadId) ||
        !writePod(out, m_rescheduleRequested) ||
        !writePod(out, m_timeSliceExpired) ||
        !writePod(out, m_pendingEeTimerInterrupts) ||
        !writePod(out, m_eeCycle) ||
        !writePod(out, m_sliceEndCycle) ||
        !writePod(out, m_vsyncTick) ||
        !writePod(out, m_vsyncFlagAddress) ||
        !writePod(out, m_vsyncTickAddress) ||
        !writePod(out, m_gsVSyncCallback) ||
        !writePod(out, m_gsVSyncCallbackGp) ||
        !writePod(out, m_gsVSyncCallbackSp))
    {
        return false;
    }

    // 4. SIF & Pad
    if (!ps2_stubs::serializeSifState(out) ||
        !ps2_stubs::serializePadState(out))
    {
        return false;
    }

    out.flush();
    if (!out.good())
    {
        return false;
    }
    out.close();

    std::error_code ec;
    std::filesystem::rename(tmpPath, path, ec);
    if (ec)
    {
        std::cerr << "[savestate] rename failed: " << ec.message() << std::endl;
        return false;
    }
    std::cerr << "[savestate] saved -> " << path << std::endl;
    return true;
}

bool EeScheduler::performLoadState(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
    {
        std::cerr << "[savestate] failed to open for read: " << path << std::endl;
        return false;
    }

    char magic[8]{};
    uint32_t version = 0u;
    if (!readBytes(in, magic, sizeof(magic)) ||
        std::memcmp(magic, kSaveStateMagic, sizeof(kSaveStateMagic)) != 0 ||
        !readPod(in, version) ||
        version != kSaveStateVersion)
    {
        std::cerr << "[savestate] invalid header in " << path << std::endl;
        return false;
    }

    // 1. PS2Memory
    PS2Memory &mem = m_runtime.m_memory;
    mem.syncVu1Worker();
    if (!readBytes(in, mem.m_rdram, PS2_RAM_SIZE) ||
        !readBytes(in, mem.m_scratchpad, PS2_SCRATCHPAD_SIZE) ||
        !readBytes(in, mem.iop_ram, kIopRamBytes) ||
        !readBytes(in, mem.m_gsVRAM, PS2_GS_VRAM_SIZE) ||
        !readBytes(in, mem.m_vu0Code, PS2_VU0_CODE_SIZE) ||
        !readBytes(in, mem.m_vu0Data, PS2_VU0_DATA_SIZE) ||
        !readBytes(in, mem.m_vu1Code, PS2_VU1_CODE_SIZE) ||
        !readBytes(in, mem.m_vu1Data, PS2_VU1_DATA_SIZE) ||
        !readPod(in, mem.gs_regs) ||
        !readPod(in, mem.vif0_regs) ||
        !readPod(in, mem.vif1_regs) ||
        !readPod(in, mem.dma_regs) ||
        !readPod(in, mem.m_eeTimers) ||
        !readPod(in, mem.m_path3Masked) ||
        !readPod(in, mem.m_vif1PendingPath2ImageQwc) ||
        !readPod(in, mem.m_vif1PendingPath2DirectHl) ||
        !readPod(in, mem.m_seenGifCopy))
    {
        return false;
    }

    uint32_t ioRegCount = 0u;
    if (!readPod(in, ioRegCount))
        return false;
    mem.m_ioRegisters.clear();
    mem.m_gifStatSlot = nullptr;
    for (uint32_t i = 0u; i < ioRegCount; ++i)
    {
        uint32_t k = 0u, v = 0u;
        if (!readPod(in, k) || !readPod(in, v))
            return false;
        mem.m_ioRegisters[k] = v;
    }

    // 2. PS2Runtime
    if (!readPod(in, m_runtime.m_cpuContext))
        return false;
    {
        std::lock_guard<std::mutex> lock(m_runtime.m_dbcPad2Mutex);
        uint32_t sockCount = 0u;
        if (!readPod(in, sockCount))
            return false;
        m_runtime.m_dbcPad2Sockets.resize(sockCount);
        for (uint32_t i = 0u; i < sockCount; ++i)
        {
            if (!readPod(in, m_runtime.m_dbcPad2Sockets[i]))
                return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_runtime.m_guestHeapMutex);
        if (!readPod(in, m_runtime.m_guestHeapBase) ||
            !readPod(in, m_runtime.m_guestHeapEnd) ||
            !readPod(in, m_runtime.m_guestHeapLimit) ||
            !readPod(in, m_runtime.m_guestHeapSuggestedBase) ||
            !readPod(in, m_runtime.m_guestHeapConfigured))
        {
            return false;
        }
        uint32_t blockCount = 0u;
        if (!readPod(in, blockCount))
            return false;
        m_runtime.m_guestHeapBlocks.resize(blockCount);
        for (uint32_t i = 0u; i < blockCount; ++i)
        {
            if (!readPod(in, m_runtime.m_guestHeapBlocks[i]))
                return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_runtime.m_eeKernelStateMutex);
        uint32_t ovCount = 0u;
        if (!readPod(in, ovCount))
            return false;
        m_runtime.m_eeSyscallOverrides.clear();
        for (uint32_t i = 0u; i < ovCount; ++i)
        {
            uint32_t k = 0u, v = 0u;
            if (!readPod(in, k) || !readPod(in, v))
                return false;
            m_runtime.m_eeSyscallOverrides[k] = v;
        }
        uint32_t mirrorCount = 0u;
        if (!readPod(in, mirrorCount))
            return false;
        m_runtime.m_eeSyscallMirrorAddresses.clear();
        for (uint32_t i = 0u; i < mirrorCount; ++i)
        {
            uint32_t addr = 0u;
            if (!readPod(in, addr))
                return false;
            m_runtime.m_eeSyscallMirrorAddresses.insert(addr);
        }
    }

    // 3. EeScheduler
    for (size_t p = 0; p < kPriorityCount; ++p)
    {
        uint32_t qCount = 0u;
        if (!readPod(in, qCount))
            return false;
        m_readyQueues[p].clear();
        for (uint32_t i = 0u; i < qCount; ++i)
        {
            int tid = 0;
            if (!readPod(in, tid))
                return false;
            m_readyQueues[p].push_back(tid);
        }
    }

    uint32_t threadCount = 0u;
    if (!readPod(in, threadCount))
        return false;
    m_threads.clear();
    for (uint32_t i = 0u; i < threadCount; ++i)
    {
        int tid = 0;
        GuestThread t{};
        if (!readPod(in, tid) ||
            !readPod(in, t.id) ||
            !readPod(in, t.context) ||
            !readPod(in, t.entry) ||
            !readPod(in, t.stack) ||
            !readPod(in, t.stackSize) ||
            !readPod(in, t.gp) ||
            !readPod(in, t.attr) ||
            !readPod(in, t.option) ||
            !readPod(in, t.arg) ||
            !readPod(in, t.initialPriority) ||
            !readPod(in, t.currentPriority) ||
            !readPod(in, t.status) ||
            !readPod(in, t.suspendCount) ||
            !readPod(in, t.wakeupCount) ||
            !readPod(in, t.ownsStack) ||
            !readPod(in, t.tlsBase) ||
            !readPod(in, t.wait.reason))
        {
            return false;
        }
        uint32_t payloadIdx = 0u;
        if (!readPod(in, payloadIdx))
            return false;
        switch (payloadIdx)
        {
        case 0u:
            t.wait.payload = std::monostate{};
            break;
        case 1u:
        {
            EeSemaphoreWait w{};
            if (!readPod(in, w))
                return false;
            t.wait.payload = w;
            break;
        }
        case 2u:
        {
            EeEventFlagWait w{};
            if (!readPod(in, w))
                return false;
            t.wait.payload = w;
            break;
        }
        case 3u:
        {
            EeVSyncWait w{};
            if (!readPod(in, w))
                return false;
            t.wait.payload = w;
            break;
        }
        case 4u:
        {
            EeExternalWait w{};
            if (!readPod(in, w))
                return false;
            t.wait.payload = w;
            break;
        }
        default:
            return false;
        }
        t.wait.completion = {};
        t.resumeCompletion = {};
        t.invocations.clear();
        t.context.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        t.context.vi[0] = 0;
        m_threads.emplace(tid, std::move(t));
    }

    uint32_t semaCount = 0u;
    if (!readPod(in, semaCount))
        return false;
    m_semaphores.clear();
    for (uint32_t i = 0u; i < semaCount; ++i)
    {
        int sid = 0;
        EeSemaphore s{};
        if (!readPod(in, sid) || !readPod(in, s.id) || !readPod(in, s.count) ||
            !readPod(in, s.maxCount) || !readPod(in, s.initCount) ||
            !readPod(in, s.attr) || !readPod(in, s.option))
        {
            return false;
        }
        uint32_t wCount = 0u;
        if (!readPod(in, wCount))
            return false;
        for (uint32_t j = 0u; j < wCount; ++j)
        {
            int w = 0;
            if (!readPod(in, w))
                return false;
            s.waiters.push_back(w);
        }
        m_semaphores.emplace(sid, std::move(s));
    }

    uint32_t evfCount = 0u;
    if (!readPod(in, evfCount))
        return false;
    m_eventFlags.clear();
    for (uint32_t i = 0u; i < evfCount; ++i)
    {
        int eid = 0;
        EeEventFlag e{};
        if (!readPod(in, eid) || !readPod(in, e.id) || !readPod(in, e.attr) ||
            !readPod(in, e.option) || !readPod(in, e.initBits) || !readPod(in, e.bits))
        {
            return false;
        }
        uint32_t wCount = 0u;
        if (!readPod(in, wCount))
            return false;
        for (uint32_t j = 0u; j < wCount; ++j)
        {
            int w = 0;
            if (!readPod(in, w))
                return false;
            e.waiters.push_back(w);
        }
        m_eventFlags.emplace(eid, std::move(e));
    }

    uint32_t alarmCount = 0u;
    if (!readPod(in, alarmCount))
        return false;
    m_alarms.clear();
    for (uint32_t i = 0u; i < alarmCount; ++i)
    {
        int aid = 0;
        EeAlarm a{};
        if (!readPod(in, aid) || !readPod(in, a))
            return false;
        m_alarms.emplace(aid, a);
    }

    uint32_t intcCount = 0u;
    if (!readPod(in, intcCount))
        return false;
    m_intcHandlers.clear();
    for (uint32_t i = 0u; i < intcCount; ++i)
    {
        int hid = 0;
        EeIrqHandler h{};
        if (!readPod(in, hid) || !readPod(in, h))
            return false;
        m_intcHandlers.emplace(hid, h);
    }

    uint32_t dmacCount = 0u;
    if (!readPod(in, dmacCount))
        return false;
    m_dmacHandlers.clear();
    for (uint32_t i = 0u; i < dmacCount; ++i)
    {
        int hid = 0;
        EeIrqHandler h{};
        if (!readPod(in, hid) || !readPod(in, h))
            return false;
        m_dmacHandlers.emplace(hid, h);
    }

    if (!readPod(in, m_nextThreadId) ||
        !readPod(in, m_nextInvocationThreadId) ||
        !readPod(in, m_nextSemaphoreId) ||
        !readPod(in, m_nextEventFlagId) ||
        !readPod(in, m_nextAlarmId) ||
        !readPod(in, m_nextIntcHandlerId) ||
        !readPod(in, m_nextDmacHandlerId) ||
        !readPod(in, m_intcHeadOrder) ||
        !readPod(in, m_intcTailOrder) ||
        !readPod(in, m_dmacHeadOrder) ||
        !readPod(in, m_dmacTailOrder) ||
        !readPod(in, m_enabledIntcMask) ||
        !readPod(in, m_enabledDmacMask) ||
        !readPod(in, m_currentThreadId) ||
        !readPod(in, m_rescheduleRequested) ||
        !readPod(in, m_timeSliceExpired) ||
        !readPod(in, m_pendingEeTimerInterrupts) ||
        !readPod(in, m_eeCycle) ||
        !readPod(in, m_sliceEndCycle) ||
        !readPod(in, m_vsyncTick) ||
        !readPod(in, m_vsyncFlagAddress) ||
        !readPod(in, m_vsyncTickAddress) ||
        !readPod(in, m_gsVSyncCallback) ||
        !readPod(in, m_gsVSyncCallbackGp) ||
        !readPod(in, m_gsVSyncCallbackSp))
    {
        return false;
    }

    // 4. SIF & Pad
    if (!ps2_stubs::deserializeSifState(in) ||
        !ps2_stubs::deserializePadState(in))
    {
        return false;
    }

    // Clear transient queues/buffers
    {
        std::lock_guard<std::mutex> lock(m_eventMutex);
        m_events.clear();
        m_deadlines.clear();
        m_pendingInvocations.clear();
        m_invocationStackTops.clear();
    }
    m_insideInterrupt = false;
    mem.m_pendingGifTransfers.clear();
    mem.m_pendingVif0Transfers.clear();
    mem.m_pendingVif1Transfers.clear();
    mem.m_path3MaskedFifo.clear();
    {
        std::lock_guard<std::mutex> lock(mem.m_completedDmacMutex);
        mem.m_completedDmacCauses.clear();
    }
    ps2Vif1ClearStalledState();

    m_runtime.memory().gs().vsyncTick.store(m_vsyncTick, std::memory_order_release);
    scheduleEvent(m_eeCycle + kVBlankPeriodCycles,
                  std::chrono::steady_clock::now() + kVBlankPeriod,
                  EeEvent{EeEventType::VBlankStart, 0, 0});
    for (const auto &[aid, alarm] : m_alarms)
    {
        const uint64_t tickCount = alarm.ticks == 0u ? 1u : static_cast<uint64_t>(alarm.ticks);
        scheduleEvent(m_eeCycle + tickCount * kAlarmTickCycles,
                      std::chrono::steady_clock::now() + std::chrono::microseconds(tickCount * kAlarmTickMicroseconds),
                      EeEvent{EeEventType::Alarm, static_cast<uint32_t>(aid), 0});
    }

    updateNextDeadline();
    m_runtime.m_gs.refreshDisplaySnapshot();
    copyMainContextToRuntime();
    publishSnapshot();
    m_eventCv.notify_all();

    std::cerr << "[savestate] loaded <- " << path << " (eeCycle=" << m_eeCycle
              << " threads=" << m_threads.size() << ")" << std::endl;
    return true;
}
