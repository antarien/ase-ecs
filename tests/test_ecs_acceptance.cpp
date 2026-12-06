/**
 * ASE ECS - ACCEPTANCE PROGRAM OF THE TICK SCHEDULER
 *
 * @file        test_ecs_acceptance.cpp
 * @brief       Judges every criterion of core/ase-ecs/acceptance/ against the real TickScheduler
 * @description PLAN_ASE_TICK, points T.0 and T.1. Every scenario drives the real
 *              internal::TickScheduler with the tick lengths its criterion names and records what the scheduler
 *              hands the schedules; no scenario hands a schedule a dt of its own, except the counter probe that
 *              shows the measure can see the fault it judges. AC-AVT-ECS-0008 reads the counters the real
 *              scheduler keeps for its net (cap_hits(), span_dropped_s()), 2026-12-06. AC-AVT-ECS-0009 ticks a real
 *              App beside an independent witness TickScheduler and judges the state the App hands upward after
 *              every tick (PLAN_ASE_TICK T.4 point 4); while the App hands nothing, every tick counts as 1.
 *
 * @module      ase-ecs
 * @layer       2 (ECS)
 * @design      DSGN_016
 * @category    process/validation/check
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-06
 * @modified    2026-12-06
 * @version     00.00.01.00003 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 */

#include <ase/ecs/app_unit.hpp>
#include <ase/ecs/internal/tick_scheduler.hpp>
// The state the App hands upward after every tick (PLAN_ASE_TICK T.4 point 4, AC-AVT-ECS-0009).
#include <ase/ecs/components/app/state/ecs_app_sta_net_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_tick_comp.hpp>
#include <ase/tests/acceptance_criterion.hpp>
#include <ase/tests/acceptance_measure.hpp>
#include <ase/tests/acceptance_outcome.hpp>
#include <ase/tests/acceptance_property.hpp>
#include <ase/tests/acceptance_verdict.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace acc = ase::tests::acceptance;
using ase::ecs::Schedule;

namespace {

// The design step of the Kinetic tier (ARCH_ASE_SCHEDULE 2.1, Dynamics 30 Hz, 33 ms) and the contract of ase-physics
// FIXED_STEP_SECONDS; written here as the design value, never read from the code under judgement.
// The schedules take dt as float (ScheduleRunner): the design step 1/30 s is the float nearest to it, the value of
// ase-physics FIXED_STEP_SECONDS (1.0f / 30.0f), against which AC-AVT-PHYSICS-0016 judges as well. Written as the
// double 1.0 / 30.0, every exact step stood 1.7e-9 s off and no step could ever meet the bound 0 (PLAN_ASE_TICK,
// Befund 2026-12-06, Falle beim Messen).
constexpr double DESIGN_STEP_S = static_cast<double>(1.0f / 30.0f);

const char* const PROGRAM_SOURCE = "core/ase-ecs/tests/test_ecs_acceptance.cpp";

/** Everything the scheduler handed the schedules during one scenario. */
struct Tape {
    std::vector<double> kinetic_dt;      // every dt handed to Dynamics
    std::vector<double> kinetic_end_s;   // the simulated time after each Dynamics run
    double kinetic_sum_s = 0.0;
    uint64_t reactive_runs = 0u;         // Transmission
    uint64_t tactical_runs = 0u;         // Perception
    uint64_t cyclic_runs = 0u;           // Dissemination
    // a falling body integrated by the Dynamics runs (semi-implicit Euler), the test system of AC-AVT-ECS-0003
    double fall_v = 0.0;
    double fall_x = 0.0;
    std::vector<double> fall_at;         // fall_x after each Dynamics run
};

void tape_run(void* user, Schedule schedule, float dt) {
    auto* tape = static_cast<Tape*>(user);
    if (schedule == Schedule::Dynamics) {
        const double step = static_cast<double>(dt);
        tape->kinetic_dt.push_back(step);
        tape->kinetic_sum_s += step;
        tape->kinetic_end_s.push_back(tape->kinetic_sum_s);
        tape->fall_v -= 9.80665 * step;
        tape->fall_x += tape->fall_v * step;
        tape->fall_at.push_back(tape->fall_x);
    } else if (schedule == Schedule::Transmission) {
        ++tape->reactive_runs;
    } else if (schedule == Schedule::Perception) {
        ++tape->tactical_runs;
    } else if (schedule == Schedule::Dissemination) {
        ++tape->cyclic_runs;
    }
}

void tape_drain(void* user) {
    (void)user;
}

/** One tick: through the real scheduler, or (free_dt, the counter probe) the frame handed to Dynamics unchanged. */
void tick_once(ase::ecs::internal::TickScheduler& scheduler, Tape& tape, float span, bool free_dt) {
    if (free_dt) {
        tape_run(&tape, Schedule::Dynamics, span);
        return;
    }
    scheduler.tick(span, tape_run, tape_drain, &tape);
}

float required(const std::vector<acc::Param>& params, const char* name) {
    return acc::param_of(params, name);
}

/** AC-AVT-ECS-0001: the largest deviation of any Kinetic dt from the design step. */
acc::Trace kinetic_step_fixed(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = static_cast<float>(DESIGN_STEP_S);
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const bool free_dt = required(params, "free_dt") > 0.5f;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    for (double elapsed = 0.0; elapsed < seconds; elapsed += tick_s) {
        tick_once(scheduler, tape, tick_s, free_dt);
    }
    for (double step : tape.kinetic_dt) {
        acc::record(trace, "step_error_s", static_cast<float>(std::fabs(step - DESIGN_STEP_S)));
    }
    return trace;
}

/**
 * AC-AVT-ECS-0002: after each tick, the time the Kinetic tier stepped is a whole number of fixed steps and lags the
 * time handed in by less than one step. account_error_s is the larger of the distance of the stepped time from the
 * nearest whole number of steps (a last substep with the rest of the tick is off that grid) and the time lost beyond
 * one step. The counter probe steps whole steps and then the rest of each tick as one more step, the variable rest
 * step the account replaces.
 */
acc::Trace kinetic_account(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const bool rest_step = required(params, "rest_step") > 0.5f;
    trace.dt = tick_s;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    double handed = 0.0;
    double probe_stepped = 0.0;
    for (double elapsed = 0.0; elapsed < seconds; elapsed += tick_s) {
        handed += tick_s;
        double stepped = 0.0;
        if (rest_step) {
            probe_stepped += tick_s;   // whole steps, then the rest of the tick as one more step
            stepped = probe_stepped;
        } else {
            scheduler.tick(tick_s, tape_run, tape_drain, &tape);
            stepped = tape.kinetic_sum_s;
        }
        const double whole = std::round(stepped / DESIGN_STEP_S) * DESIGN_STEP_S;
        const double off_grid = std::fabs(stepped - whole);
        const double lost = std::max(0.0, handed - stepped - DESIGN_STEP_S);
        acc::record(trace, "account_error_s", static_cast<float>(std::max(off_grid, lost)));
    }
    return trace;
}

/** AC-AVT-ECS-0003: the state of an integrating test system under two partitions of the same simulated time. */
acc::Trace kinetic_partition(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = static_cast<float>(DESIGN_STEP_S);
    const float tick_s = required(params, "tick_s");
    const float fine_s = required(params, "fine_s");
    const float seconds = required(params, "seconds");
    const bool free_dt = required(params, "free_dt") > 0.5f;
    if (!(tick_s > 0.0f) || !(fine_s > 0.0f) || !(seconds > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler fine_scheduler;
    ase::ecs::internal::TickScheduler coarse_scheduler;
    Tape fine;
    Tape coarse;
    for (double elapsed = 0.0; elapsed < seconds; elapsed += fine_s) {
        tick_once(fine_scheduler, fine, fine_s, false);
    }
    for (double elapsed = 0.0; elapsed < seconds; elapsed += tick_s) {
        tick_once(coarse_scheduler, coarse, tick_s, free_dt);
    }
    // each state of the coarse partition against the fine one at the same simulated time
    size_t j = 0u;
    for (size_t i = 0u; i < coarse.kinetic_end_s.size(); ++i) {
        const double at = coarse.kinetic_end_s[i];
        while (j + 1u < fine.kinetic_end_s.size() && fine.kinetic_end_s[j + 1u] <= at + 1e-9) {
            ++j;
        }
        if (fine.kinetic_end_s.empty() || fine.kinetic_end_s[j] > at + 1e-9 || j + 1u >= fine.kinetic_end_s.size()) {
            continue;
        }
        double fine_x = fine.fall_at[j];
        if (std::fabs(fine.kinetic_end_s[j] - at) > 1e-9) {
            const double span = fine.kinetic_end_s[j + 1u] - fine.kinetic_end_s[j];
            const double part = (at - fine.kinetic_end_s[j]) / span;
            fine_x = fine.fall_at[j] + (fine.fall_at[j + 1u] - fine.fall_at[j]) * part;
        }
        acc::record(trace, "state_diff", static_cast<float>(std::fabs(coarse.fall_at[i] - fine_x)));
    }
    return trace;
}

/** AC-AVT-ECS-0004: runs each slow tier is short of after the ticks, against the runs its frequency asks. */
acc::Trace slow_tier_runs(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const bool one_per_tick = required(params, "one_per_tick") > 0.5f;
    trace.dt = tick_s;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    double handed = 0.0;
    uint64_t ticks = 0u;
    for (double elapsed = 0.0; elapsed < seconds; elapsed += tick_s) {
        handed += tick_s;
        ++ticks;
        if (one_per_tick) {
            // the counter probe: every slow tier runs at most once per tick, the rest of its account thrown away
            tape.reactive_runs = ticks;
            tape.tactical_runs = ticks;
            tape.cyclic_runs = std::min<uint64_t>(ticks, static_cast<uint64_t>(handed));
        } else {
            scheduler.tick(tick_s, tape_run, tape_drain, &tape);
        }
        // one run of phase: a tier whose account starts at 0 or at its offset (plan T.2 point 4) runs its whole
        // intervals, so the count it is short of is the whole intervals handed in minus one minus its runs
        const auto missing = [&](double hz, uint64_t runs) {
            const double asked = std::floor(handed * hz + 1e-6) - 1.0;
            return static_cast<float>(std::max(0.0, asked - static_cast<double>(runs)));
        };
        const float worst = std::max({missing(20.0, tape.reactive_runs), missing(10.0, tape.tactical_runs),
                                      missing(1.0, tape.cyclic_runs)});
        acc::record(trace, "runs_missing", worst);
    }
    return trace;
}

/** AC-AVT-ECS-0005: one outlier tick, then ticks of one step; every step 1/30 s and no time lost after recovery. */
acc::Trace kinetic_cap_net(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = static_cast<float>(DESIGN_STEP_S);
    const float outlier_s = required(params, "outlier_s");
    const float recover_s = required(params, "recover_s");
    const bool free_dt = required(params, "free_dt") > 0.5f;
    if (!(outlier_s > 0.0f) || !(recover_s > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    double handed = 0.0;
    const float step = static_cast<float>(DESIGN_STEP_S);
    // normal operation: ticks of one step, the net must never hold time back
    for (int i = 0; i < 30; ++i) {
        handed += step;
        tick_once(scheduler, tape, step, free_dt);
    }
    handed += outlier_s;
    tick_once(scheduler, tape, outlier_s, free_dt);
    for (double elapsed = 0.0; elapsed < recover_s; elapsed += step) {
        handed += step;
        tick_once(scheduler, tape, step, free_dt);
    }
    for (double dt : tape.kinetic_dt) {
        acc::record(trace, "cap_net_error_s", static_cast<float>(std::fabs(dt - DESIGN_STEP_S)));
    }
    acc::record(trace, "cap_net_error_s",
                static_cast<float>(std::max(0.0, handed - tape.kinetic_sum_s - DESIGN_STEP_S)));
    return trace;
}

/**
 * AC-AVT-ECS-0008: the net of the Kinetic account, read from the counters the real scheduler keeps for it
 * (TickScheduler::cap_hits(), ticks in which KINETIC_STEPS_MAX held whole steps back, and span_dropped_s(), the time
 * beyond KINETIC_SPAN_MAX the account did not hold). Ticks of one step as the budget of a pass allows, one tick of
 * outlier_s with an empty account, then ticks of one step again. net_hits after every tick is cap_hits() plus 1 once
 * span_dropped_s() is above 0. The counter probe hands one tick of outlier_s above KINETIC_SPAN_MAX, the span the
 * account cannot hold. No scenario names KINETIC_STEPS_MAX or KINETIC_SPAN_MAX: the scheduler counts, the
 * scenario only reads.
 */
acc::Trace kinetic_net_hits(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = static_cast<float>(DESIGN_STEP_S);
    const float outlier_s = required(params, "outlier_s");
    const float recover_s = required(params, "recover_s");
    if (!(outlier_s > 0.0f) || !(recover_s > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    const float step = static_cast<float>(DESIGN_STEP_S);
    const auto record_net = [&]() {
        const double hits = static_cast<double>(scheduler.cap_hits()) + (scheduler.span_dropped_s() > 0.0 ? 1.0 : 0.0);
        acc::record(trace, "net_hits", static_cast<float>(hits));
    };
    for (int i = 0; i < 30; ++i) {
        tick_once(scheduler, tape, step, false);
        record_net();
    }
    tick_once(scheduler, tape, outlier_s, false);
    record_net();
    for (double elapsed = 0.0; elapsed < recover_s; elapsed += step) {
        tick_once(scheduler, tape, step, false);
        record_net();
    }
    return trace;
}

/**
 * AC-AVT-ECS-0009: the state of the Kinetic tier and of its net the App hands upward after every tick, judged against
 * a witness: an independent TickScheduler that gets the same ticks and computes the same state on its own. ticks
 * ticks of pass_s, one tick of outlier_s, ticks ticks of pass_s again. publish_diff after every tick is the largest
 * deviation over simulated time, account, steps of the last tick, cap_hits and span_dropped_s; a missing published
 * state counts 1. The counter probe gives the witness lead_ticks ticks of pass_s ahead, so the App's state is one
 * tick behind.
 */
acc::Trace app_tick_published(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = static_cast<float>(DESIGN_STEP_S);
    const float pass_s = required(params, "pass_s");
    const float outlier_s = required(params, "outlier_s");
    const float ticks = required(params, "ticks");
    const float lead_ticks = acc::param_of(params, "lead_ticks");
    if (!(pass_s > 0.0f) || !(outlier_s > 0.0f) || !(ticks > 0.0f)) {
        return trace;
    }
    ase::ecs::App app;
    ase::ecs::internal::TickScheduler witness;
    Tape tape;
    for (int i = 0; i < static_cast<int>(lead_ticks); ++i) {
        witness.tick(pass_s, tape_run, tape_drain, &tape);
    }
    const auto tick_both = [&](float span) {
        app.tick(span);
        witness.tick(span, tape_run, tape_drain, &tape);
        double diff = 1.0;  // no published state at all counts 1
        auto& registry = app.registry();
        auto tick_view = registry.view<ase::ecs::EcsAppStaTickComponent>();
        auto net_view = registry.view<ase::ecs::EcsAppStaNetComponent>();
        if (tick_view.begin() != tick_view.end() && net_view.begin() != net_view.end()) {
            const auto& state = tick_view.get<ase::ecs::EcsAppStaTickComponent>(*tick_view.begin());
            const auto& net = net_view.get<ase::ecs::EcsAppStaNetComponent>(*net_view.begin());
            diff = std::fabs(state.kinetic_time_s - witness.kinetic_time_s());
            diff = std::max(diff, std::fabs(state.kinetic_account_s - witness.kinetic_account_s()));
            diff = std::max(diff, std::fabs(static_cast<double>(state.kinetic_last_steps) -
                                            static_cast<double>(witness.kinetic_last_steps())));
            diff = std::max(diff,
                            std::fabs(static_cast<double>(net.cap_hits) - static_cast<double>(witness.cap_hits())));
            diff = std::max(diff, std::fabs(net.span_dropped_s - witness.span_dropped_s()));
        }
        acc::record(trace, "publish_diff", static_cast<float>(diff));
    };
    for (int i = 0; i < static_cast<int>(ticks); ++i) {
        tick_both(pass_s);
    }
    tick_both(outlier_s);
    for (int i = 0; i < static_cast<int>(ticks); ++i) {
        tick_both(pass_s);
    }
    return trace;
}

acc::Scenario scenario_named(const std::string& name) {
    if (name == "kinetic_step_fixed") return kinetic_step_fixed;
    if (name == "kinetic_account") return kinetic_account;
    if (name == "kinetic_partition") return kinetic_partition;
    if (name == "slow_tier_runs") return slow_tier_runs;
    if (name == "kinetic_cap_net") return kinetic_cap_net;
    if (name == "kinetic_net_hits") return kinetic_net_hits;
    if (name == "app_tick_published") return app_tick_published;
    return {};
}

}  // namespace

TEST_CASE("usecase:100357: every acceptance criterion of ase-ecs holds, breaks under its counter probe and holds for every draw") {
    const std::vector<acc::Criterion> criteria = acc::load_criteria(ASE_ECS_ACCEPTANCE_DIR);
    REQUIRE(!criteria.empty());
    std::vector<acc::Outcome> outcomes(criteria.size());
    std::vector<acc::Outcome> unfinished(criteria.size());
    for (acc::Outcome& outcome : unfinished) {
        outcome.fault = "the run did not finish: ended by the ctest timeout or a crash before its verdict";
    }
    const std::string pending =
        acc::write_verdict(ASE_ECS_ACCEPTANCE_DIR, "ase-ecs", ASE_ACCEPTANCE_BUILD, criteria, unfinished);
    CHECK_MESSAGE(pending.empty(), "the red verdict before the run did not land: " << pending);
    for (uint32_t i = 0u; i < criteria.size(); ++i) {
        const acc::Criterion& criterion = criteria[i];
        CAPTURE(criterion.file);
        CHECK_MESSAGE(criterion.fault.empty(), criterion.fault);
        if (!criterion.fault.empty()) {
            continue;
        }
        const acc::Scenario scenario = scenario_named(criterion.scenario);
        CHECK_MESSAGE(static_cast<bool>(scenario), "no scenario " << criterion.scenario << " in ase-ecs");
        if (!scenario) {
            outcomes[i].fault = "no scenario " + criterion.scenario + " in ase-ecs";
            outcomes[i].fault_source = PROGRAM_SOURCE;
            continue;
        }
        outcomes[i] = acc::assess(criterion, scenario);
        const acc::Outcome& outcome = outcomes[i];
        MESSAGE(criterion.id << " [" << criterion.state << "] nominal: " << outcome.nominal.detail
                             << " · counter: " << outcome.counter.detail << " · draws "
                             << std::string(outcome.property_held ? "held" : "FAILED"));
        CHECK_MESSAGE(outcome.fault.empty(), criterion.id << " cannot be judged: " << outcome.fault);
        if (criterion.state != "active") {
            continue;
        }
        CHECK_MESSAGE(outcome.nominal.passed, criterion.id << " does not hold: " << outcome.nominal.detail);
        CHECK_MESSAGE(outcome.counter_broke, criterion.id << " cannot see its fault: " << outcome.counter.detail);
        CHECK_MESSAGE(outcome.property_held, criterion.id << " fails for a drawn parameter set");
    }
    const std::string written =
        acc::write_verdict(ASE_ECS_ACCEPTANCE_DIR, "ase-ecs", ASE_ACCEPTANCE_BUILD, criteria, outcomes);
    CHECK_MESSAGE(written.empty(), "the verdict did not land: " << written);
}
