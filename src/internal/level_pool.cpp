/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        level_pool.cpp
 * @brief       LevelPool - worker threads that run the indices of one level, the calling thread among them
 * @description The lanes are read once, from the affinity mask of the process (sched_getaffinity, the cores the
 *              operating system lets it run on; on a system without one, the cores it reports), so the budget run
 *              pinned to its reserved cores gets one lane per reserved core and a phone one per core it may use;
 *              no number of cores or workers stands in the code (F2079, operator order 2026-12-17 point 6). The
 *              workers start at the first level with more than one index. After a level a worker keeps its core for
 *              LANE_SPIN_NS and watches the number of the next level, then sleeps on a condition variable; run() wakes
 *              the sleeping ones only, so the levels of one pass reach spinning lanes without a wake of the scheduler
 *              and a frame gap parks them (F2079, AC-AVT-ECS-0019). A level hands out its indices through one atomic ticket that carries the
 *              number of the level beside the next index, so a worker that wakes late takes an index of its own level
 *              only and never one of the next with the job of the last; run() returns once every index ran and no
 *              worker reports, and never waits for a worker that took no index. A level that stands names the indices its lanes still run, after a
 *              second and then at every doubling of its standing time, from a lane that waits (LevelStall): the
 *              waits of the pool wake once a second for that and sleep otherwise. Internal implementation detail of
 *              ase-ecs.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-17
 * @modified    2026-12-22
 * @version     00.01.14.00010 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * CORE INFRASTRUCTURE IMPLEMENTATION COMPLIANCE
 *
 * [ ] NOT an ECS System implementation
 * [ ] Layer dependencies correct (L0: no ASE deps, L1: L0 only)
 * [ ] Own header included FIRST
 * [ ] No global mutable state
 * [ ] No static initialization order fiasco
 * [ ] Thread-safe implementations (pure or mutex-protected)
 * [ ] All error conditions handled
 * [ ] No exceptions thrown (use Result<T> pattern)
 * [ ] Implementation details in anonymous namespace
 * [ ] No inline implementations of template specializations here
 * [ ] Platform-specific code isolated and documented
 * [ ] Performance-critical code profiled and optimized
 */

#include <ase/ecs/internal/level_pool.hpp>

#include <ase/containers/vector.hpp>
#include <ase/utils/clock.hpp>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#if defined(__linux__) || defined(__APPLE__)
#include <pthread.h>
#include <time.h>
#endif
#if defined(__linux__)
#include <sched.h>
#endif

namespace ase::ecs::internal {

namespace {

/** The first report of a standing level, and the time a wait of the pool sleeps before it looks again. */
constexpr int64_t STALL_FIRST_S = 1;
constexpr uint32_t NO_INDEX = UINT32_MAX;
/** The ticket of a level: the number of the level in the high half, the next index in the low half. */
constexpr uint32_t TICKET_LEVEL_SHIFT = 32u;
/**
 * How long a lane keeps its core after a level, and the calling thread after its own indices, before it sleeps. A
 * wake through the condition variable costs more than three systems of 50 us run in a level (AC-AVT-ECS-0019 draw:
 * share 0.143683 at three systems), so the levels of one pass, which follow each other within this window, find their
 * lanes awake; the gap between two frames is far longer, and there every lane sleeps.
 */
constexpr int64_t LANE_SPIN_NS = 200000;
/** The clock is read every this many turns of a spin plus one, so a spin costs pauses, not clock reads. */
constexpr uint32_t LANE_SPIN_CLOCK_MASK = 63u;

/** One turn of a spin: tells the core the thread waits, so the other hardware thread of the core runs on. */
inline void spin_pause() noexcept {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#else
    std::this_thread::yield();
#endif
}

/** Spins while `held` holds, at most LANE_SPIN_NS; reports whether it ended before the window ran out. */
template <typename Held>
bool spin_while(Held held) noexcept {
    const int64_t until = ase::utils::monotonic_nanos() + LANE_SPIN_NS;
    uint32_t turns = 0u;
    while (held()) {
        spin_pause();
        if ((++turns & LANE_SPIN_CLOCK_MASK) == 0u && ase::utils::monotonic_nanos() >= until) {
            return false;
        }
    }
    return true;
}

/**
 * The cores the process may run on. Linux and Android: the affinity mask of the process (a budget run pinned with
 * taskset reads its pinned cores here); elsewhere, or when the mask cannot be read, the cores the system reports.
 */
uint32_t allowed_cores() noexcept {
#if defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        const int count = CPU_COUNT(&set);
        if (count > 0) {
            return static_cast<uint32_t>(count);
        }
    }
#endif
    const unsigned reported = std::thread::hardware_concurrency();
    return reported > 0u ? static_cast<uint32_t>(reported) : 1u;
}

/**
 * Waits on `cv` for at most one report interval and reports whether the interval ran out (a wake that ended it early
 * reads false; a spurious one is harmless, every caller checks its condition again). POSIX: the timed wait of the
 * condition variable under std::condition_variable, on its own clock; elsewhere a plain wait, and a standing level
 * is not named there.
 */
bool wait_interval(std::condition_variable& cv, std::unique_lock<std::mutex>& lock) noexcept {
#if defined(__linux__) || defined(__APPLE__)
    timespec until{};
    ::clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += STALL_FIRST_S;
    return ::pthread_cond_timedwait(cv.native_handle(), lock.mutex()->native_handle(), &until) != 0;
#else
    cv.wait(lock);
    return false;
#endif
}

}  // namespace

struct LevelPool::Impl {
    std::mutex mutex;
    std::condition_variable wake;  // a new level, or the end
    std::condition_variable done;  // the level ran and every worker left it
    // the number of the level the workers are woken for: written under mutex, read by spinning workers without it
    std::atomic<uint64_t> epoch{0u};
    uint32_t parked = 0u;          // workers asleep on wake (under mutex): run() wakes only when one sleeps
    // the end of the pool: written under mutex, read by spinning workers without it
    std::atomic<bool> stopping{false};
    bool started = false;
    // workers that entered worker_loop (under mutex): start() returns only once every lane stands
    uint32_t up = 0u;
    std::condition_variable came_up;  // a worker entered worker_loop
    LevelJob job = nullptr;
    LevelStall stall = nullptr;
    void* context = nullptr;
    uint32_t count = 0u;
    uint32_t inside = 0u;  // workers that report the running level and read its context meanwhile
    std::atomic<uint64_t> ticket{0u};  // the number of the running level and its next index (TICKET_LEVEL_SHIFT)
    std::atomic<uint32_t> finished{0u};
    // the time a worker took the first index of the running level; 0 until one did (LevelWakes)
    std::atomic<int64_t> first_take_ns{0};
    // how the indices of the running level fell on the lanes (LevelSlowest): written by the lanes inside work()
    std::atomic<uint32_t> most_takes{0u};
    std::atomic<uint32_t> lanes_took{0u};
    std::atomic<int64_t> last_start_ns{0};
    LevelWakes woken;                   // written by the calling thread at the end of run(), read by wakes()
    LevelSlowest slowest;               // written by the calling thread at the end of run(), read by slowest()
    int64_t begin_ns = 0;               // the start of the running level; 0 between levels
    std::atomic<int64_t> report_ns{0};  // the next report of the running level is due at this time
    uint32_t lanes = 1u;
    std::unique_ptr<std::atomic<uint32_t>[]> running;  // per lane: the index it runs, NO_INDEX between two
    ase::containers::Vector<std::thread> workers;

    /**
     * Takes the indices of level `level` until none is left or another level runs. AN INDEX IS TAKEN ONLY UNDER ITS
     * OWN LEVEL NUMBER (F2079): a worker that woke for a level that ended meanwhile reads another number in the
     * ticket and leaves without touching the context, so run() never waits for a worker that took no index. The one
     * that finishes the last index of a level a worker ran wakes the calling thread.
     */
    uint32_t work(uint32_t lane, LevelJob level_job, void* level_context, uint32_t level_count,
                  uint32_t level) noexcept {
        uint32_t took = 0u;  // the indices this lane took in this level (LevelSlowest)
        uint64_t taken = ticket.load(std::memory_order_acquire);
        for (;;) {
            if (static_cast<uint32_t>(taken >> TICKET_LEVEL_SHIFT) != level ||
                static_cast<uint32_t>(taken) >= level_count) {
                // the most indices one lane took: a lane that took none leaves the number as it stands
                uint32_t most = most_takes.load(std::memory_order_relaxed);
                while (took > most && !most_takes.compare_exchange_weak(most, took, std::memory_order_acq_rel,
                                                                        std::memory_order_relaxed)) {
                }
                return took;
            }
            if (!ticket.compare_exchange_weak(taken, taken + 1u, std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
                continue;  // another lane took this index; taken holds the ticket as it stands now
            }
            const uint32_t index = static_cast<uint32_t>(taken);
            // the first index of a worker dates its start: the earliest ends the wait for the lanes (LevelWakes), the
            // latest names the worker that started last (LevelSlowest)
            if (lane != 0u && took == 0u) {
                const int64_t now = ase::utils::monotonic_nanos();
                int64_t none = 0;
                first_take_ns.compare_exchange_strong(none, now, std::memory_order_acq_rel, std::memory_order_relaxed);
                lanes_took.fetch_add(1u, std::memory_order_acq_rel);
                int64_t last = last_start_ns.load(std::memory_order_relaxed);
                while (now > last && !last_start_ns.compare_exchange_weak(last, now, std::memory_order_acq_rel,
                                                                          std::memory_order_relaxed)) {
                }
            }
            ++took;
            running[lane].store(index, std::memory_order_release);
            level_job(level_context, index, lane);
            running[lane].store(NO_INDEX, std::memory_order_release);
            if (finished.fetch_add(1u, std::memory_order_acq_rel) + 1u == level_count && lane != 0u) {
                const std::lock_guard<std::mutex> lock(mutex);
                done.notify_one();
            }
            taken = ticket.load(std::memory_order_acquire);
        }
    }

    /**
     * Names every index a lane still runs once the report of the level is due, then moves the next report to twice
     * the time the level has stood. One caller wins the report (the exchange); the caller holds the level open, as
     * the calling thread inside run() or a worker counted in inside, so context stays valid while it reports.
     */
    void report(LevelStall level_stall, void* level_context, int64_t level_begin) noexcept {
        const int64_t now = ase::utils::monotonic_nanos();
        int64_t due = report_ns.load(std::memory_order_acquire);
        if (level_stall == nullptr || level_begin == 0 || now < due) {
            return;
        }
        const int64_t stood = now - level_begin;
        if (!report_ns.compare_exchange_strong(due, level_begin + 2 * stood, std::memory_order_acq_rel)) {
            return;
        }
        for (uint32_t lane = 0u; lane < lanes; ++lane) {
            const uint32_t index = running[lane].load(std::memory_order_acquire);
            if (index != NO_INDEX) {
                level_stall(level_context, index, lane, static_cast<uint64_t>(stood / ase::utils::NANOS_PER_MILLI));
            }
        }
    }

    void worker_loop(uint32_t lane) noexcept {
#if defined(__linux__)
        const std::string name = "ase-lane-" + std::to_string(lane);
        pthread_setname_np(pthread_self(), name.c_str());
#endif
        {
            const std::lock_guard<std::mutex> lock(mutex);
            ++up;
        }
        came_up.notify_one();
        uint64_t seen = 0u;
        for (;;) {
            LevelJob level_job = nullptr;
            void* level_context = nullptr;
            uint32_t level_count = 0u;
            uint32_t level = 0u;
            // the next level of the pass comes within the window: the lane sees its number without a wake
            spin_while([this, seen] {
                return epoch.load(std::memory_order_acquire) == seen && !stopping.load(std::memory_order_acquire);
            });
            {
                std::unique_lock<std::mutex> lock(mutex);
                // A worker that waits for the next level while the current one stands reports it: the lane that
                // blocks cannot name itself (LevelStall).
                while (!stopping && epoch == seen) {
                    ++parked;
                    const bool interval_ran_out = wait_interval(wake, lock);
                    --parked;
                    if (!interval_ran_out || begin_ns == 0 || stall == nullptr) {
                        continue;
                    }
                    const LevelStall level_stall = stall;
                    void* const stalled_context = context;
                    const int64_t level_begin = begin_ns;
                    ++inside;  // the level stays open while this worker reads its context
                    lock.unlock();
                    report(level_stall, stalled_context, level_begin);
                    lock.lock();
                    --inside;
                    done.notify_one();
                }
                if (stopping) {
                    return;
                }
                seen = epoch;
                // A worker that wakes only after run() closed the level (begin_ns back at 0, written under this lock)
                // never enters it: its context is gone (B3935). One that read the level here and lost its core until
                // the level closed meets another number in the ticket and takes nothing (work).
                if (begin_ns == 0) {
                    continue;
                }
                // THE WAKE RUNS ALONG THE LANES (register P1247, AC-AVT-ECS-0007): run() wakes one sleeping lane, and
                // every lane that enters a level wakes the next one still asleep, so each lane joins while the calling
                // thread stood in one wake call only (kernel run 1797923399-2: 186453 us in notify_all over the run)
                if (parked != 0u) {
                    wake.notify_one();
                }
                level_job = job;
                level_context = context;
                level_count = count;
                level = static_cast<uint32_t>(epoch);
            }
            work(lane, level_job, level_context, level_count, level);
        }
    }

    void start() noexcept {
        started = true;
        workers.reserve(lanes - 1u);
        for (uint32_t lane = 1u; lane < lanes; ++lane) {
            workers.emplace_back([this, lane] { worker_loop(lane); });
        }
        // THE LANES STAND BEFORE THE FIRST PASS (AC-AVT-ECS-0019, register P1779): a thread just created has not
        // entered its loop yet, and the first tick of a fresh App followed App::startup at once, so its levels ran on
        // the calling thread alone (lane_share tick 0: cpu 0.031052 s of wall 0.033369 s on four lanes)
        std::unique_lock<std::mutex> lock(mutex);
        came_up.wait(lock, [this] { return up + 1u >= lanes; });
    }
};

LevelPool::LevelPool() : impl_(std::make_unique<Impl>()) {
    impl_->lanes = allowed_cores();
    impl_->running = std::make_unique<std::atomic<uint32_t>[]>(impl_->lanes);
    for (uint32_t lane = 0u; lane < impl_->lanes; ++lane) {
        impl_->running[lane].store(NO_INDEX, std::memory_order_relaxed);
    }
}

LevelPool::~LevelPool() {
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopping.store(true, std::memory_order_release);
    }
    impl_->wake.notify_all();
    for (std::thread& worker : impl_->workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

uint32_t LevelPool::lanes() const noexcept {
    return impl_->lanes;
}

void LevelPool::start() noexcept {
    if (impl_->lanes > 1u && !impl_->started) {
        impl_->start();
    }
}

void LevelPool::run(uint32_t count, LevelJob job, LevelStall stall, void* context) noexcept {
    if (count == 0u) {
        return;
    }
    if (impl_->lanes <= 1u || count == 1u) {
        for (uint32_t index = 0u; index < count; ++index) {
            job(context, index, 0u);
        }
        return;
    }
    if (!impl_->started) {
        impl_->start();
    }
    const int64_t begin = ase::utils::monotonic_nanos();
    uint32_t level = 0u;
    bool wake_parked = false;
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->job = job;
        impl_->stall = stall;
        impl_->context = context;
        impl_->count = count;
        impl_->finished.store(0u, std::memory_order_release);
        impl_->first_take_ns.store(0, std::memory_order_release);
        impl_->most_takes.store(0u, std::memory_order_release);
        impl_->lanes_took.store(0u, std::memory_order_release);
        impl_->last_start_ns.store(0, std::memory_order_release);
        impl_->begin_ns = begin;
        impl_->report_ns.store(begin + STALL_FIRST_S * ase::utils::NANOS_PER_SECOND, std::memory_order_release);
        // the ticket names the level before the number is posted: a spinning worker that reads the new number reads
        // its ticket too
        const uint64_t next_epoch = impl_->epoch.load(std::memory_order_relaxed) + 1u;
        level = static_cast<uint32_t>(next_epoch);
        impl_->ticket.store(static_cast<uint64_t>(level) << TICKET_LEVEL_SHIFT, std::memory_order_release);
        impl_->epoch.store(next_epoch, std::memory_order_release);
        // read under the lock: a worker that parks after it sees this epoch and never waits for it
        wake_parked = impl_->parked != 0u;
    }
    int64_t notified_ns = 0;  // how long the calling thread stood in the wake call (register P1245)
    if (wake_parked) {
        const int64_t notify_begin = ase::utils::monotonic_nanos();
        impl_->wake.notify_one();  // the first lane wakes the next (worker_loop, register P1247)
        notified_ns = ase::utils::monotonic_nanos() - notify_begin;
    }
    const uint32_t own = impl_->work(0u, job, context, count, level);
    // the last lanes of a short level end within the window: the calling thread sees it without a wake
    spin_while([this, count] { return impl_->finished.load(std::memory_order_acquire) < count; });
    std::unique_lock<std::mutex> lock(impl_->mutex);
    // the calling thread, done with its own indices, names the lanes that still stand (LevelStall)
    while (impl_->finished.load(std::memory_order_acquire) < count || impl_->inside != 0u) {
        if (!wait_interval(impl_->done, lock)) {
            continue;
        }
        lock.unlock();
        impl_->report(stall, context, begin);
        lock.lock();
    }
    impl_->begin_ns = 0;
    // THE SLOWEST LEVEL IS KEPT WITH HOW ITS INDICES FELL (register P1240, AC-AVT-ECS-0019): every lane left the level
    // above, so the numbers its lanes wrote stand
    const int64_t ended = ase::utils::monotonic_nanos();
    const uint64_t wall = ended > begin ? static_cast<uint64_t>(ended - begin) : 0u;
    if (wall > impl_->slowest.wall_ns) {
        LevelSlowest& slow = impl_->slowest;
        const int64_t last_start = impl_->last_start_ns.load(std::memory_order_acquire);
        slow.wall_ns = wall;
        slow.count = count;
        slow.own = own;
        slow.most = impl_->most_takes.load(std::memory_order_acquire);
        slow.lanes_took = impl_->lanes_took.load(std::memory_order_acquire);
        slow.last_start_ns = last_start > begin ? static_cast<uint64_t>(last_start - begin) : 0u;
    }
    // A LEVEL THAT WOKE A SLEEPING LANE IS COUNTED WITH ITS WAIT (AC-AVT-ECS-0019): until the first worker took an
    // index the calling thread ran the level alone; every worker left the level above, so the time stands
    if (wake_parked) {
        LevelWakes& woken = impl_->woken;
        ++woken.levels;
        const uint64_t notified = notified_ns > 0 ? static_cast<uint64_t>(notified_ns) : 0u;
        woken.notify_ns += notified;
        woken.notify_worst_ns = notified > woken.notify_worst_ns ? notified : woken.notify_worst_ns;
        woken.level_worst_ns = wall > woken.level_worst_ns ? wall : woken.level_worst_ns;
        const int64_t taken_ns = impl_->first_take_ns.load(std::memory_order_acquire);
        if (taken_ns == 0) {
            ++woken.untaken;
        } else {
            const uint64_t delay = taken_ns > begin ? static_cast<uint64_t>(taken_ns - begin) : 0u;
            woken.first_ns = woken.levels - woken.untaken == 1u ? delay : woken.first_ns;
            woken.delay_ns += delay;
            woken.worst_ns = delay > woken.worst_ns ? delay : woken.worst_ns;
        }
    }
}

LevelWakes LevelPool::wakes() const noexcept {
    return impl_->woken;
}

LevelSlowest LevelPool::slowest() const noexcept {
    return impl_->slowest;
}

}  // namespace ase::ecs::internal
