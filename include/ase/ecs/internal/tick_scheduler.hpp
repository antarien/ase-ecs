#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        tick_scheduler.hpp
 * @brief       Data-driven tick loop using schedule metadata
 * @description Replaces 13 hardcoded accumulators with a single data-driven loop.
 *              Uses schedule_interval() and schedule_tier() from schedule.hpp as SSOT, and
 *              fires the game-time events of every tick through one drain before Conclusion
 *              (ARCH_ASE_SCHEDULE section 6.3).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation/algorithm
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @created     2026-02-01
 * @modified    2026-12-06
 * @version     00.01.14.00064 [fix]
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

#include <ase/ecs/schedule.hpp>

#include <ase/containers/array.hpp>

namespace ase::ecs::internal {

/**
 * TIER CONFIGURATION (derived from schedule.hpp SSOT)
 *
 * Tier configuration for tick scheduling.
 * Each tier groups schedules that run at the same frequency.
 */
struct TierConfig {
    const char* name;           // Tier name (e.g., "Frame", "Kinetic")
    float interval;             // Interval in seconds (0 = every frame)
    bool fixed_timestep;        // Physics tier: fixed steps of exactly interval with an account (PLAN_ASE_TICK T.2)
    const Schedule* schedules;  // Array of schedules in this tier
    size_t schedule_count;      // Number of schedules
};

// Schedule arrays for each tier (defined in cpp)
extern const Schedule FRAME_SCHEDULES[];
extern const Schedule KINETIC_SCHEDULES[];
extern const Schedule REACTIVE_SCHEDULES[];
extern const Schedule TACTICAL_SCHEDULES[];
extern const Schedule ADAPTIVE_SCHEDULES[];
extern const Schedule PROGRESSIVE_SCHEDULES[];
extern const Schedule CYCLIC_SCHEDULES[];
extern const Schedule GRADUAL_SCHEDULES[];
extern const Schedule INCREMENTAL_SCHEDULES[];
extern const Schedule AMBIENT_SCHEDULES[];
extern const Schedule PERIODIC_SCHEDULES[];
extern const Schedule EPOCHAL_SCHEDULES[];
extern const Schedule EXTENDED_SCHEDULES[];
extern const Schedule DIURNAL_SCHEDULES[];

// Number of tiers
constexpr size_t TIER_COUNT = 14;

// Slots of the game-time run counters: one per value from GameDawn to Aevrix, the sparse enum
// range of the game-time schedules (schedule.hpp); a value without a schedule keeps its slot at 0.
constexpr size_t GAMETIME_SLOT_COUNT =
    static_cast<size_t>(Schedule::Aevrix) - static_cast<size_t>(Schedule::GameDawn) + 1u;

// Get tier configurations (defined in cpp)
const TierConfig* get_tier_configs();

/**
 * TICK SCHEDULER
 *
 * Callback type for running a schedule.
 *
 * @param user     opaque pointer handed back unchanged - the caller's own object
 * @param schedule The schedule to run
 * @param dt       Delta time for this schedule
 *
 * A PLAIN FUNCTION POINTER plus a user pointer, not a std::function. The house form for
 * callbacks in this tree is exactly this pair (see TuiLogCallback in ase-log), and it is not a
 * stylistic preference: a std::function erases the callee's type, may allocate, and calls
 * through an indirection the optimiser cannot see past - inside a tick loop that fires up to
 * 66 times per frame.
 *
 * The user pointer is what makes the plain pointer sufficient. The one caller needs its own
 * object inside the callback, which a capture-less lambda cannot carry; it hands it in here
 * instead, and gets it back at the front of every call.
 */
using ScheduleRunner = void (*)(void* user, Schedule schedule, float dt);

/**
 * Callback type for draining the game-time events of one tick.
 *
 * @param user opaque pointer handed back unchanged - the caller's own object
 *
 * Called once per tick, after the real-time tiers and before Conclusion (ARCH_ASE_SCHEDULE
 * section 6.3). The scheduler knows nothing of the calendar and holds no registry: whoever owns
 * the registry reads the requests there, runs each named game-time schedule and reports every run
 * back through note_event_run(). Same pair as ScheduleRunner, for the same reasons.
 */
using EventDrain = void (*)(void* user);

/**
 * Data-driven tick scheduler.
 * Manages accumulators for each tier and calls schedules at correct intervals.
 */
class TickScheduler {
public:
    TickScheduler();

    /**
     * Process one frame tick: the real-time tiers, then the game-time events, then Conclusion.
     * @param dt    Frame delta time
     * @param run   Callback to execute schedules
     * @param drain Callback that fires the game-time events of this tick, once, before Conclusion
     * @param user  opaque pointer passed through to every invocation of run and drain
     */
    void tick(float dt, ScheduleRunner run, EventDrain drain, void* user);

    /**
     * Count one run of a game-time schedule, reported by the drain.
     *
     * Game-time schedules belong to no tier, so the tier counters cannot count them; the drain
     * that ran one reports it here, and runs() answers for it like for any other schedule.
     *
     * @param schedule the game-time schedule that ran; any other schedule is not counted
     */
    void note_event_run(Schedule schedule) noexcept;

    /**
     * Reset all accumulators and counters.
     */
    void reset();

    /**
     * Set maximum frame time (clamped if exceeded).
     */
    void set_max_frame_time(float max_dt) { max_frame_time_ = max_dt; }

    /**
     * The longest frame tick() takes as it is; a longer dt is clamped to it and the rest is lost.
     *
     * Read by the embedded host for the one tick of a frame: it ticks min(elapsed, this ceiling)
     * once and files the absolute real position on its port, where ase-time lays its clock in one
     * write (KernelEmbeddedHost::advance). Read here, from the running scheduler, so that the
     * number has exactly one home and no caller holds it a second time.
     */
    [[nodiscard]] float max_frame_time() const noexcept { return max_frame_time_; }

    /**
     * How often this scheduler ran one schedule since construction or the last reset().
     *
     * Counted where the tier runs, never derived from time: every schedule of a tier runs
     * exactly when its tier runs, so the count of the tier is the count of each of its
     * schedules, and the physics tier runs - and counts - once per fixed step of 1/30 s, as often per tick as
     * the number of whole fixed steps on its account (PLAN_ASE_TICK T.2). Conclusion runs once at the end of every tick. A game-time schedule counts each
     * run its drain reported through note_event_run().
     *
     * @param schedule the schedule to look up
     * @return the number of runs; 0 for a schedule this scheduler does not drive (lifecycle
     *         schedules) and for a game-time schedule no event has fired yet
     */
    [[nodiscard]] uint64_t runs(Schedule schedule) const noexcept;

    /**
     * The simulated time of the Kinetic tier after its last step: the number of fixed steps since construction or
     * the last reset() times the step of 1/30 s (PLAN_ASE_TICK T.2 point 5). The handover to the drawing reads it.
     */
    [[nodiscard]] double kinetic_time_s() const noexcept;

    /** The fixed steps the Kinetic tier ran in the last tick (PLAN_ASE_TICK T.2). */
    [[nodiscard]] uint32_t kinetic_last_steps() const noexcept { return kinetic_last_steps_; }

    /** The time on the account of the Kinetic tier after the last tick, in [0, 1/30 s) while the net holds nothing. */
    [[nodiscard]] double kinetic_account_s() const noexcept;

    /** Ticks in which the net KINETIC_STEPS_MAX held whole steps back (PLAN_ASE_TICK T.2); 0 in operation. */
    [[nodiscard]] uint64_t cap_hits() const noexcept { return cap_hits_; }

    /** Real time beyond KINETIC_SPAN_MAX the account did not hold: the absence the clock seeks over. */
    [[nodiscard]] double span_dropped_s() const noexcept { return span_dropped_s_; }

private:
    ase::containers::Array<double, TIER_COUNT> accumulators_;  // account of each tier with an interval, in seconds
    ase::containers::Array<uint64_t, TIER_COUNT> tier_runs_;  // runs of each tier, index as TIER_CONFIGS
    ase::containers::Array<uint64_t, GAMETIME_SLOT_COUNT> event_runs_;  // runs per game-time value, index value - GameDawn
    uint64_t tick_count_ = 0;                                  // ticks, and with them runs of Conclusion
    uint64_t kinetic_steps_ = 0;                               // fixed steps of the Kinetic tier (PLAN_ASE_TICK T.2)
    uint32_t kinetic_last_steps_ = 0;                          // fixed steps of the last tick
    uint64_t cap_hits_ = 0;                                    // ticks the net held whole steps back
    double span_dropped_s_ = 0.0;                              // real time beyond KINETIC_SPAN_MAX
    float max_frame_time_ = 0.25f;
};

}  // namespace ase::ecs::internal
