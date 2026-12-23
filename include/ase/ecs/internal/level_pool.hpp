#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        level_pool.hpp
 * @brief       LevelPool - the worker threads of the scheduler that run one level of a schedule side by side
 * @description The parallel pass of App::run_schedule (F2079): the systems of one level of a schedule share no
 *              storage, context entry or hub write (internal/level_plan.hpp), so the pool hands their indices to
 *              its lanes, the calling thread being one of them, and returns once every index ran. The number of
 *              lanes is read at run time from the cores the operating system lets the process run on (the affinity
 *              mask; on a system without one, the cores it reports): no core number and no worker count stands in
 *              the code. One allowed core means one lane, and the pass runs serially on the calling thread. The
 *              concurrency belongs to the scheduler alone: no system starts a thread or takes a lock. A lane that
 *              has nothing to do watches for the next level through a short window (LANE_SPIN_NS) and then sleeps
 *              on a condition variable; a level that finds a lane asleep wakes it, and the pool counts those wakes
 *              (LevelWakes). Included by app.cpp only.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-17
 * @modified    2026-12-22
 * @version     00.01.14.00006 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * CORE INFRASTRUCTURE COMPLIANCE
 *
 * [ ] NOT an ECS Component or System
 * [ ] Layer dependencies correct (L0: no ASE deps, L1: L0 only)
 * [ ] No global mutable state (constexpr/const only)
 * [ ] No singletons or static mutable variables
 * [ ] Thread-safe by design (pure functions or explicit mutex)
 * [ ] All public functions documented with @brief, @param, @return
 * [ ] constexpr where possible (compile-time evaluation)
 * [ ] noexcept where possible (no-throw guarantee)
 * [ ] [[nodiscard]] on functions returning values
 * [ ] No magic numbers (use named constants)
 * [ ] No implicit conversions (use explicit constructors)
 * [ ] Header-only OR header+cpp pattern (not mixed)
 * [ ] Include guards via #pragma once
 * [ ] Namespace matches module: ase::{module}
 * [ ] No circular dependencies
 * [ ] No macros (except include guards) - use constexpr/templates
 * [ ] API stable (changes require version bump)
 */

#include <cstdint>
#include <memory>

namespace ase::ecs::internal {

/** The work of one level: job(context, index, lane) for every index below count. */
using LevelJob = void (*)(void* context, uint32_t index, uint32_t lane);

/**
 * A level that stands: stall(context, index, lane, waited_ms) for every index a lane still runs once the level has
 * run a second, two, four and so on. It runs on a lane that waits, never on the one that stands, so a tick blocked
 * on a lock or a wait names its system while it blocks (F2079: a stalled level showed every thread blocked and no
 * system name).
 */
using LevelStall = void (*)(void* context, uint32_t index, uint32_t lane, uint64_t waited_ms);

/**
 * The wakes of sleeping lanes over the life of a pool (AC-AVT-ECS-0019): a level that finds a lane asleep wakes it,
 * and until the first worker takes an index the calling thread runs the level alone. The times run from the start of
 * such a level to the first index a worker took in it; a woken level whose indices the calling thread took alone
 * counts under untaken and adds no time.
 */
struct LevelWakes {
    uint64_t levels = 0u;    // levels that found a lane asleep and woke it
    uint64_t untaken = 0u;   // of them: levels in which no worker took an index
    uint64_t delay_ns = 0u;  // summed over the others: start of the level to the first index a worker took
    uint64_t worst_ns = 0u;  // the longest of those delays
    uint64_t first_ns = 0u;  // the delay of the first woken level a worker took an index in
    // the wake call itself and the woken level as a whole (register P1245, AC-AVT-ECS-0019): a calling thread that
    // stands in notify_all stands off the work of its level, and the level shows it in its wall time
    uint64_t notify_ns = 0u;        // summed over the woken levels: the time the calling thread stood in notify_all
    uint64_t notify_worst_ns = 0u;  // the longest of those calls
    uint64_t level_worst_ns = 0u;   // the longest woken level, start of run() to its end
};

/**
 * The slowest level over the life of a pool (register P1240, AC-AVT-ECS-0019): the level that ran longest from the
 * start of run() to its end, with how its indices fell on the lanes. A level whose calling thread took most of its
 * indices while the workers started late tells a slow start; one whose indices fell evenly tells a slow index.
 */
struct LevelSlowest {
    uint64_t wall_ns = 0u;        // start of run() to its end
    uint32_t count = 0u;          // the indices of the level
    uint32_t own = 0u;            // the indices the calling thread took
    uint32_t most = 0u;           // the most indices one lane took, the calling thread included
    uint32_t lanes_took = 0u;     // the worker lanes that took at least one index
    uint64_t last_start_ns = 0u;  // start of the level to the first index of the worker that took its first last
};

class LevelPool {
public:
    LevelPool();
    ~LevelPool();
    LevelPool(const LevelPool&) = delete;
    LevelPool& operator=(const LevelPool&) = delete;

    /**
     * @brief The lanes a level runs on: the cores the process may run on, the calling thread included.
     * @return At least 1.
     */
    [[nodiscard]] uint32_t lanes() const noexcept;

    /**
     * @brief Starts the lane threads once, before the first pass, so no level of a pass pays their creation.
     */
    void start() noexcept;

    /**
     * @brief Runs job for every index below count over all lanes and returns when every index ran.
     * @param count   The indices of the level.
     * @param job     The work of one index; lane names the lane it runs on, 0 for the calling thread.
     * @param stall   Names the indices still running while the level stands (LevelStall).
     * @param context Handed to job and stall unchanged.
     */
    void run(uint32_t count, LevelJob job, LevelStall stall, void* context) noexcept;

    /**
     * @brief The wakes of sleeping lanes so far; read on the calling thread between two levels.
     * @return The levels that woke a lane and the times until a worker took the first index (LevelWakes).
     */
    [[nodiscard]] LevelWakes wakes() const noexcept;

    /**
     * @brief The slowest level so far; read on the calling thread between two levels.
     * @return Its time and how its indices fell on the lanes (LevelSlowest).
     */
    [[nodiscard]] LevelSlowest slowest() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ase::ecs::internal
