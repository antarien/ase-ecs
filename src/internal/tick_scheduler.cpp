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
 * @modified    2026-12-13
 * @version     00.01.29.00083 [core]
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
#include <ase/log/log.hpp>

namespace ase::ecs::internal {

namespace {

// PLAN_ASE_TICK T.2: the fixed step of the Kinetic tier is its interval in TIER_CONFIGS, 1/30 s (ARCH_ASE_SCHEDULE
// 2.1 and 6.1, "Fixed timestep loops with accumulator"); the same value as the catalog row fixed_step.fixed_step_seconds of ase-physics. Every
// run of Dynamics, Kinematics and Collision gets exactly this step; there is no substep, no last step with the rest
// of a tick and no dt of the frame.

// PLAN_ASE_TICK T.2: the longest real span the account of the Kinetic tier holds, in seconds (B1347). Time beyond it
// (an app that lay in the background) is not stepped: the clock seeks (ARCH_ASE_KERNEL_EMBEDDED, "Time without
// Pause"), and the bodies do not walk the whole absence.
constexpr double KINETIC_SPAN_MAX = 4.0;

// The index of the tiers with an interval that tick() and reset() name, as TIER_CONFIGS below orders them.
constexpr size_t KINETIC_TIER = 1u;
constexpr size_t TACTICAL_TIER = 3u;
constexpr size_t ADAPTIVE_TIER = 4u;
constexpr size_t PROGRESSIVE_TIER = 5u;
constexpr size_t CYCLIC_TIER = 6u;

// PLAN_ASE_TICK T.2: the most fixed steps of the Kinetic tier in one tick, the net against the spiral of death. It
// is the number of whole steps KINETIC_SPAN_MAX holds, so the net never throws away time the account may hold: a
// tick runs at most this many steps of 1/30 s, the rest stays on the account and runs in the following ticks
// (AC-AVT-ECS-0005, AC-AVT-KERNEL-0003). In operation the net never takes hold: every pass is shorter than one step
// (PLAN_ASE_TICK T.7, AC-AVT-KERNEL-0002), so a tick carries one step or none.
constexpr uint32_t KINETIC_STEPS_MAX = 120u;

// PLAN_ASE_TICK T.2 point 4: the fixed offset of the account of each slow tier at the start, in fixed steps of the
// Kinetic tier. A tier first comes due (offset + 1/2) steps after the start and then every interval: Tactical in the
// steps 0, 3, 6, ...; Adaptive 1, 7, 13, ...; Progressive 2, 17, 32, ...; Cyclic 4, 34, 64, ... No two of the four
// are due in the same step, and the half step keeps every due time off the edge of a step. Server and client use the
// same constants. Reactive and the tiers from Gradual on start at 0.
constexpr double TACTICAL_OFFSET_STEPS = 0.0;
constexpr double ADAPTIVE_OFFSET_STEPS = 1.0;
constexpr double PROGRESSIVE_OFFSET_STEPS = 2.0;
constexpr double CYCLIC_OFFSET_STEPS = 4.0;

// PLAN_ASE_TICK T.7 point 2 (AC-AVT-ADP-GODOT-0004): THE SCHEDULES OF THE CYCLIC TIER RUN IN THREE PASSES, in fixed
// steps of the Kinetic tier after the due time of the tier, in the order of CYCLIC_SCHEDULES: Dissemination at the
// due time, Preservation 10 steps and Observation 19 steps after it. Each schedule still runs once per second with
// the interval of the tier as dt, and Preservation and Observation still see what Dissemination wrote in the same
// second. The three in one pass cost the host tick of 27932 us that broke the frame budget in the adapter run of
// 2026-12-09 11:22 (ase-hub@Preservation 4320, ase-render-data@Observation 2853, ase-terrain@Dissemination 2207 us).
// The steps 14 and 23 of each cycle (4 + 10, 4 + 19) are due times of neither Tactical (0, 3, 6, ...), Adaptive
// (1, 7, 13, ...) nor Progressive (2, 17, 32, ...), so no pass gains a slow tier by the spread.
constexpr double CYCLIC_PRESERVATION_PHASE_STEPS = 10.0;
constexpr double CYCLIC_OBSERVATION_PHASE_STEPS = 19.0;

// PLAN_ASE_TICK T.7 point 2 (AC-AVT-ECS-0007, register B3589): THE SCHEDULES OF THE TACTICAL TIER RUN IN FOUR PASSES,
// the way the Cyclic tier spreads its three. Perception at the due time of the tier, Reaction a quarter step after it,
// Navigation one and a quarter and Evaluation two and a quarter steps after it, in the order of TACTICAL_SCHEDULES and
// all before the next due time (3 steps later). Each schedule still runs once per interval (0.1 s) with the interval
// as dt, and Reaction still decides on what Perception saw in the same interval. The four in one pass cost one pass of
// the kernel budget run 1797214610 a Tactical run of 20119 us against its share of 2292 us (ase-perception@Perception
// 8430, ase-bdi@Reaction 7633, ase-hub@Evaluation 1790 us). With passes of 1/60 s the due times (offset + 1/2 step)
// end in the passes at 0.5, 1.0, 2.0 and 3.0 steps of each interval: Perception shares its pass with no other slow
// tier, Reaction, Navigation and Evaluation share theirs with a Kinetic step, and the passes at 1.5 and 2.5 steps stay
// to Adaptive, Progressive and the Cyclic schedules (due at 1, 2, 4, 14 and 23 steps plus 1/2).
constexpr double TACTICAL_REACTION_PHASE_STEPS = 0.25;
constexpr double TACTICAL_NAVIGATION_PHASE_STEPS = 1.25;
constexpr double TACTICAL_EVALUATION_PHASE_STEPS = 2.25;

// The most schedules one slow tier holds in TIER_CONFIGS (Tactical and Adaptive hold 4): the size of the list of the
// next crossings in TickScheduler::tick.
constexpr size_t SLOW_TIER_SCHEDULES_MAX = 4u;

}  // namespace

// SCHEDULE ARRAYS (grouped by tier), internal linkage: one copy per module, none shared by name (ODR)

namespace {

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

}  // namespace

// TIER CONFIGURATION TABLE

static const TierConfig TIER_CONFIGS[TIER_COUNT] = {
    // Frame (~60Hz) - every tick
    {"Frame",       0.0f,       false, FRAME_SCHEDULES,       4},
    // Kinetic (30Hz) - physics in fixed steps of exactly this interval with an account (PLAN_ASE_TICK T.2)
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
    accumulators_.fill(0.0);
    // PLAN_ASE_TICK T.2 point 4: the slow tiers start with their fixed offset, so Tactical, Adaptive, Progressive and
    // Cyclic are never due in the same pass; the account holds interval - (offset + 1/2) steps.
    const TierConfig* configs = get_tier_configs();
    const double step = static_cast<double>(configs[KINETIC_TIER].interval);
    const auto offset = [&](size_t tier, double steps) {
        accumulators_[tier] = static_cast<double>(configs[tier].interval) - (steps + 0.5) * step;
    };
    offset(TACTICAL_TIER, TACTICAL_OFFSET_STEPS);
    offset(ADAPTIVE_TIER, ADAPTIVE_OFFSET_STEPS);
    offset(PROGRESSIVE_TIER, PROGRESSIVE_OFFSET_STEPS);
    offset(CYCLIC_TIER, CYCLIC_OFFSET_STEPS);
    kinetic_steps_ = 0u;
    kinetic_last_steps_ = 0u;
    cap_hits_ = 0u;
    cap_held_ = false;
    span_dropped_s_ = 0.0;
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
    // PLAN_ASE_TICK T.2: the real span of this tick goes onto the account of every tier with an interval; the Frame
    // tier and Conclusion take the frame time clamped to max_frame_time_.
    const double span = dt > 0.0f ? static_cast<double>(dt) : 0.0;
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
            // PLAN_ASE_TICK T.2: FIXED STEP WITH AN ACCOUNT (ARCH_ASE_SCHEDULE 6.1; Fiedler, "Fix Your Timestep!").
            // The span of the tick goes onto the account; every whole step of config.interval (1/30 s) on it runs
            // once, with exactly that step as dt, and the rest stays on the account for the next tick. No step is
            // longer, none shorter, none takes a rest. PLAN_ASE_TICK T.2: a tick brings at most KINETIC_SPAN_MAX onto
            // the account; time beyond it is the absence the clock seeks over (span_dropped_s). The rest already on
            // the account is time of earlier ticks, owed to the simulation, and is never cut (B2475, AC-AVT-ECS-0010:
            // cutting account plus rest lost almost a whole step in every tick of KINETIC_SPAN_MAX).
            // KINETIC_STEPS_MAX is the net: a tick it stops keeps its rest.
            const double step = static_cast<double>(config.interval);
            const double brought = span < KINETIC_SPAN_MAX ? span : KINETIC_SPAN_MAX;
            span_dropped_s_ += span - brought;
            accumulators_[tier] += brought;
            uint32_t steps = 0u;
            while (accumulators_[tier] >= step && steps < KINETIC_STEPS_MAX) {
                for (size_t i = 0; i < config.schedule_count; ++i) {
                    run(user, config.schedules[i], config.interval);
                }
                ++tier_runs_[tier];
                ++steps;
                accumulators_[tier] -= step;
            }
            const bool held = accumulators_[tier] >= step;
            if (held) {
                ++cap_hits_;   // the net held whole steps back; they run in the following ticks
            }
            // PLAN_ASE_TICK T.2 point 2: a grip of the net writes one line per change, the grip with the count of
            // ticks it held and the net's bound, the release when a tick runs its account under one step again.
            if (held && !cap_held_) {
                log::warn(log::WRN::CAT::CAPACITY_REACHED, "TickScheduler", "kinetic_steps_max",
                          static_cast<float>(cap_hits_), static_cast<float>(KINETIC_STEPS_MAX));
            } else if (!held && cap_held_) {
                log::info("[TickScheduler] net released after {} held ticks, account {:.4f} s", cap_hits_,
                          accumulators_[tier]);
            }
            cap_held_ = held;
            kinetic_steps_ += steps;
            kinetic_last_steps_ = steps;
        } else {
            // PLAN_ASE_TICK T.2 point 3: every slow tier keeps its account (as before B0967) and runs as often as
            // whole intervals lie on it, each run with its interval as dt; the rest stays on the account. A tick
            // brings at most KINETIC_SPAN_MAX onto it, the bound of the Kinetic account: beyond it the clock seeks
            // (ARCH_ASE_KERNEL_EMBEDDED, "Time without Pause"), and no tier replays the whole absence.
            //
            // PLAN_ASE_TICK T.2 point 3 and T.7 point 2: the account, its bound KINETIC_SPAN_MAX and the interval of
            // every slow tier stay as they are, and every schedule still runs once per whole interval with the
            // interval as dt; only the place in the interval differs. A schedule of a slow tier runs where the account
            // crosses its phase. Every phase is 0 except those of the Cyclic tier (CYCLIC_PRESERVATION_PHASE_STEPS,
            // CYCLIC_OBSERVATION_PHASE_STEPS) and of the Tactical tier (TACTICAL_REACTION_PHASE_STEPS,
            // TACTICAL_NAVIGATION_PHASE_STEPS, TACTICAL_EVALUATION_PHASE_STEPS), each below the interval of its tier and
            // rising in the order of its schedules; with all phases 0 the walk below runs the schedules of the tier in their
            // order once per crossed interval, the same runs as before. The crossings of this tick run in the order of
            // their time, a tie in the order of the schedules. A tier's runs count its first schedule. The account
            // stands in [0, interval) between ticks (reset() starts every slow tier there), so the next crossing of a
            // phase is the phase itself while the account stands below it, else one interval later.
            const double interval = static_cast<double>(config.interval);
            const double kinetic_step = static_cast<double>(configs[KINETIC_TIER].interval);
            const double before = accumulators_[tier];
            double after = before + (span < KINETIC_SPAN_MAX ? span : KINETIC_SPAN_MAX);
            // PLAN_ASE_TICK T.2 point 3 and T.7 point 2: the phases of the Cyclic and of the Tactical tier, in fixed steps
            // after the due time of the tier; every other slow tier runs its schedules at the due time. The account,
            // its bound and the interval stay; only the place of a schedule in the interval differs.
            const ase::containers::Array<double, SLOW_TIER_SCHEDULES_MAX> cyclic_phases{
                0.0, CYCLIC_PRESERVATION_PHASE_STEPS, CYCLIC_OBSERVATION_PHASE_STEPS, 0.0};
            const ase::containers::Array<double, SLOW_TIER_SCHEDULES_MAX> tactical_phases{
                0.0, TACTICAL_REACTION_PHASE_STEPS, TACTICAL_NAVIGATION_PHASE_STEPS, TACTICAL_EVALUATION_PHASE_STEPS};
            const auto phase = [&](size_t index) -> double {
                if (index >= SLOW_TIER_SCHEDULES_MAX || (tier != CYCLIC_TIER && tier != TACTICAL_TIER)) {
                    return 0.0;
                }
                return (tier == CYCLIC_TIER ? cyclic_phases[index] : tactical_phases[index]) * kinetic_step;
            };
            ase::containers::Array<double, SLOW_TIER_SCHEDULES_MAX> next{};
            const size_t count = config.schedule_count < SLOW_TIER_SCHEDULES_MAX ? config.schedule_count
                                                                                 : SLOW_TIER_SCHEDULES_MAX;
            for (size_t i = 0; i < count; ++i) {
                next[i] = before < phase(i) ? phase(i) : phase(i) + interval;
            }
            while (true) {
                size_t due = count;
                for (size_t i = 0; i < count; ++i) {
                    if (next[i] <= after && (due == count || next[i] < next[due])) {
                        due = i;
                    }
                }
                if (due == count) {
                    break;
                }
                run(user, config.schedules[due], config.interval);
                if (due == 0u) {
                    ++tier_runs_[tier];
                }
                next[due] += interval;
            }
            while (after >= interval) {
                after -= interval;
            }
            accumulators_[tier] = after;
        }
    }

    // The game-time events of this tick, once, after the real-time tiers: whatever they write,
    // the Conclusion below already sees (ARCH_ASE_SCHEDULE section 6.3).
    drain(user);

    // Conclusion always runs at end of frame
    run(user, Schedule::Conclusion, dt);
    ++tick_count_;
}

double TickScheduler::kinetic_time_s() const noexcept {
    // PLAN_ASE_TICK T.2 point 5: the simulated time after the last Kinetic step, a whole number of fixed steps.
    return static_cast<double>(kinetic_steps_) * static_cast<double>(get_tier_configs()[KINETIC_TIER].interval);
}

double TickScheduler::kinetic_account_s() const noexcept {
    return accumulators_[KINETIC_TIER];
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
