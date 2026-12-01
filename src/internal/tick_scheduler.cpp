/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        tick_scheduler.cpp
 * @brief       Data-driven tick loop using schedule metadata
 * @description Drives every schedule from its own interval and tier instead of
 *              from hardcoded accumulators. schedule_interval() and
 *              schedule_tier() in schedule.hpp are the SSOT; the arrays below
 *              only group the schedules by tier so one loop can walk them.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation/algorithm
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @created     2026-02-01
 * @modified    2026-12-01
 * @version     00.01.27.00077 [feat]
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

#include <ase/ecs/internal/tick_scheduler.hpp>

#include <ase/utils/clock.hpp>

namespace ase::ecs::internal {

namespace {

// The share of a tick's real time the catch-up steps of the fixed-step tier may take in wall time (P0773). Below
// one half a pass that catches up can never grow the next pass without bound: a pass of W seconds of other work
// ends at most at 2 W, never in the spiral of a catch-up that pays for itself.
constexpr float KINETIC_CATCHUP_WALL_SHARE = 0.5f;

// The longest real span one tick moves the fixed-step tier by, in seconds (B1347). The other tiers keep the frame
// ceiling max_frame_time_; the tier that carries every body and the walking figure follows the real time of a pass
// up to this bound, because passes of 0.78 to 3.19 s on VM100 moved the figure by 0.25 s each and it crept. Beyond
// the bound (an app that lay in the background) the clock seeks, and the bodies do not walk the whole absence.
constexpr float KINETIC_SPAN_MAX = 4.0f;

}  // namespace

// SCHEDULE ARRAYS (grouped by tier)

const Schedule FRAME_SCHEDULES[] = {
    Schedule::Reception,
    Schedule::Ingestion,
    Schedule::Integration,
    Schedule::Production,
};

const Schedule KINETIC_SCHEDULES[] = {
    Schedule::Dynamics,
    Schedule::Kinematics,
    Schedule::Collision,
};

const Schedule REACTIVE_SCHEDULES[] = {
    Schedule::Transmission,
    Schedule::Synchronization,
};

const Schedule TACTICAL_SCHEDULES[] = {
    Schedule::Perception,
    Schedule::Reaction,
    Schedule::Navigation,
    Schedule::Evaluation,
};

const Schedule ADAPTIVE_SCHEDULES[] = {
    Schedule::Deliberation,
    Schedule::Aggregation,
    Schedule::Correlation,
    Schedule::Coordination,
};

const Schedule PROGRESSIVE_SCHEDULES[] = {
    Schedule::Modulation,
    Schedule::Regulation,
    Schedule::Adaptation,
};

const Schedule CYCLIC_SCHEDULES[] = {
    Schedule::Dissemination,
    Schedule::Preservation,
    Schedule::Observation,
};

const Schedule GRADUAL_SCHEDULES[] = {
    Schedule::Accumulation,
    Schedule::Consolidation,
};

const Schedule INCREMENTAL_SCHEDULES[] = {
    Schedule::Maintenance,
    Schedule::Reconciliation,
};

const Schedule AMBIENT_SCHEDULES[] = {
    Schedule::Maturation,
    Schedule::Degradation,
};

const Schedule PERIODIC_SCHEDULES[] = {
    Schedule::Regeneration,
    Schedule::Decomposition,
};

const Schedule EPOCHAL_SCHEDULES[] = {
    Schedule::Evolution,
    Schedule::Erosion,
};

const Schedule EXTENDED_SCHEDULES[] = {
    Schedule::Succession,
    Schedule::Transformation,
};

const Schedule DIURNAL_SCHEDULES[] = {
    Schedule::Culmination,
    Schedule::Renewal,
};

// TIER CONFIGURATION TABLE

static const TierConfig TIER_CONFIGS[TIER_COUNT] = {
    // Frame (~60Hz) - every tick
    {"Frame",       0.0f,       false, FRAME_SCHEDULES,       4},
    // Kinetic (30Hz) - physics with fixed timestep
    {"Kinetic",     1.0f/30.0f, true,  KINETIC_SCHEDULES,     3},
    // Reactive (20Hz) - network sync
    {"Reactive",    1.0f/20.0f, false, REACTIVE_SCHEDULES,    2},
    // Tactical (10Hz) - fast AI
    {"Tactical",    1.0f/10.0f, false, TACTICAL_SCHEDULES,    4},
    // Adaptive (5Hz) - AI planning
    {"Adaptive",    1.0f/5.0f,  false, ADAPTIVE_SCHEDULES,    4},
    // Progressive (2Hz) - slow adjustments
    {"Progressive", 1.0f/2.0f,  false, PROGRESSIVE_SCHEDULES, 3},
    // Cyclic (1Hz) - regular intervals
    {"Cyclic",      1.0f,       false, CYCLIC_SCHEDULES,      3},
    // Gradual (10s) - slow accumulation
    {"Gradual",     10.0f,      false, GRADUAL_SCHEDULES,     2},
    // Incremental (1min) - maintenance
    {"Incremental", 60.0f,      false, INCREMENTAL_SCHEDULES, 2},
    // Ambient (5min) - very slow
    {"Ambient",     300.0f,     false, AMBIENT_SCHEDULES,     2},
    // Periodic (15min) - periodic
    {"Periodic",    900.0f,     false, PERIODIC_SCHEDULES,    2},
    // Epochal (1h) - hourly
    {"Epochal",     3600.0f,    false, EPOCHAL_SCHEDULES,     2},
    // Extended (6h) - quarter-day
    {"Extended",    21600.0f,   false, EXTENDED_SCHEDULES,    2},
    // Diurnal (24h) - daily
    {"Diurnal",     86400.0f,   false, DIURNAL_SCHEDULES,     2},
};

const TierConfig* get_tier_configs() {
    return TIER_CONFIGS;
}

// TICK SCHEDULER IMPLEMENTATION

TickScheduler::TickScheduler() {
    reset();
}

void TickScheduler::reset() {
    accumulators_.fill(0.0f);
    tier_runs_.fill(0u);
    event_runs_.fill(0u);
    tick_count_ = 0u;
}

void TickScheduler::note_event_run(Schedule schedule) noexcept {
    if (!is_gametime_schedule(schedule)) {
        return;
    }
    const size_t slot = static_cast<size_t>(schedule) - static_cast<size_t>(Schedule::GameDawn);
    if (slot < GAMETIME_SLOT_COUNT) {
        ++event_runs_[slot];
    }
}

void TickScheduler::tick(float dt, ScheduleRunner run, EventDrain drain, void* user) {
    // The real span of this tick for the fixed-step tier, bounded by KINETIC_SPAN_MAX; every other tier and
    // Conclusion take the frame time clamped to max_frame_time_ (B1347).
    const float span = dt < KINETIC_SPAN_MAX ? dt : KINETIC_SPAN_MAX;
    if (dt > max_frame_time_) {
        dt = max_frame_time_;
    }

    const TierConfig* configs = get_tier_configs();

    for (size_t tier = 0; tier < TIER_COUNT; ++tier) {
        const auto& config = configs[tier];

        if (config.interval <= 0.0f) {
            // Frame tier: run every tick
            for (size_t i = 0; i < config.schedule_count; ++i) {
                run(user, config.schedules[i], dt);
            }
            ++tier_runs_[tier];
        } else if (config.fixed_timestep) {
            // Physics tier: ONE STEP PER TICK OF THE REAL SPAN CLAMPED TO THE INTERVAL, THEN CATCH-UP STEPS OF THE
            // INTERVAL, THEN ONE CLOSING STEP FOR WHAT THE WALL BUDGET LEFT (register B0967, P0773, B1347). The
            // walking figure and every body move in this tier: with one step per tick a pass of 2 s moved them by
            // 1/30 s, so they crept, and their pace followed the length of the pass instead of real time. The span
            // is the real time of the tick up to KINETIC_SPAN_MAX, not the frame clamped to max_frame_time_: the
            // clamp alone held a pass of 3 s to 0.25 s of walking. The rest of the span goes onto the tier's
            // account; whole intervals of it run as further steps while the wall time this tier spent in the tick
            // stays under its share of the span, so a slow pass never pays for itself with a longer one. What is
            // still on the account then runs as ONE closing step of its whole length: the bodies cover the real
            // span of the pass in coarser steps instead of losing it, and the account keeps less than one interval.
            const float step = span < config.interval ? span : config.interval;
            const int64_t began_ns = ase::utils::monotonic_nanos();
            for (size_t i = 0; i < config.schedule_count; ++i) {
                run(user, config.schedules[i], step);
            }
            ++tier_runs_[tier];
            accumulators_[tier] += span - step;
            const int64_t budget_ns = static_cast<int64_t>(
                span * KINETIC_CATCHUP_WALL_SHARE * static_cast<float>(ase::utils::NANOS_PER_SECOND));
            while (accumulators_[tier] >= config.interval &&
                   ase::utils::monotonic_nanos() - began_ns < budget_ns) {
                for (size_t i = 0; i < config.schedule_count; ++i) {
                    run(user, config.schedules[i], config.interval);
                }
                ++tier_runs_[tier];
                accumulators_[tier] -= config.interval;
            }
            if (accumulators_[tier] >= config.interval) {
                const float closing = accumulators_[tier];
                for (size_t i = 0; i < config.schedule_count; ++i) {
                    run(user, config.schedules[i], closing);
                }
                ++tier_runs_[tier];
                accumulators_[tier] = 0.0f;
            }
        } else {
            // Variable timestep: at most one run per tick with the interval as dt; the account never keeps a
            // whole interval after a run.
            accumulators_[tier] += dt;
            if (accumulators_[tier] >= config.interval) {
                for (size_t i = 0; i < config.schedule_count; ++i) {
                    run(user, config.schedules[i], config.interval);
                }
                ++tier_runs_[tier];
                accumulators_[tier] -= config.interval;
                if (accumulators_[tier] >= config.interval) {
                    accumulators_[tier] = 0.0f;
                }
            }
        }
    }

    // The game-time events of this tick, once, after the real-time tiers: whatever they write,
    // the Conclusion below already sees (ARCH_ASE_SCHEDULE section 6.3).
    drain(user);

    // Conclusion always runs at end of frame
    run(user, Schedule::Conclusion, dt);
    ++tick_count_;
}

uint64_t TickScheduler::runs(Schedule schedule) const noexcept {
    // Conclusion stands in no tier table: tick() runs it once after the tiers, every tick.
    if (schedule == Schedule::Conclusion) {
        return tick_count_;
    }
    // A game-time schedule stands in no tier either: its drain reported every run.
    if (is_gametime_schedule(schedule)) {
        const size_t slot = static_cast<size_t>(schedule) - static_cast<size_t>(Schedule::GameDawn);
        return (slot < GAMETIME_SLOT_COUNT) ? event_runs_[slot] : 0u;
    }
    const TierConfig* configs = get_tier_configs();
    for (size_t tier = 0; tier < TIER_COUNT; ++tier) {
        for (size_t i = 0; i < configs[tier].schedule_count; ++i) {
            if (configs[tier].schedules[i] == schedule) {
                return tier_runs_[tier];
            }
        }
    }
    return 0u;
}

}  // namespace ase::ecs::internal
