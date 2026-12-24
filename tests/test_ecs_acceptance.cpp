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
 *              AC-AVT-ECS-0011 binds conditions::every_n_ticks(n) (run_condition.hpp, PLAN_ASE_TICK T.7 point 7) to a
 *              probe system in Reception, which runs once in every tick, and judges how often the probe ticks and
 *              the dt it is handed: the time since its last tick, never one tick's dt.
 *              AC-AVT-ECS-0012 judges the phase of the four slow tiers after reset() against PLAN_ASE_TICK T.2 point
 *              4, AC-AVT-ECS-0013 the round trip of a question and its answer through the hub between Dissemination,
 *              Reception and Regulation (PLAN_ASE_TICK, Befund Regressionen aus T.2, points 8 and 9 (c)).
 *              AC-AVT-ECS-0015 judges the slices of the Dissemination of the Cyclic tier (PLAN_ASE_TICK T.7 point 2) on a
 *              real App of the embedded host: no pass carries the whole second of Dissemination, every system and
 *              every element of a sliced system runs exactly once per interval, in the order of the schedule.
 *              AC-AVT-ECS-0016 reads the log beside the counters of AC-AVT-ECS-0008: no tick up to the span the
 *              account holds writes a line about the net (PLAN_ASE_TICK T.2 point 2).
 *              AC-AVT-ECS-0017 to 0020, 0022 and 0023 judge the parallel schedule of ARCH_ASE_SCHEDULE 6.1a (F2079,
 *              written by the testing instance, F2093): the real level plan, the same state on one lane, on every
 *              lane and in reverse order, the cores used, the lane journal, the hidden couplings of the generated
 *              access table and the storages laid in a pass.
 *              AC-AVT-ECS-0025 judges the creates of the lane journal under a burst that moves from system to system:
 *              every birth stands after its pass, and its number does not depend on the lanes.
 *              AC-AVT-ECS-0028 reads the log of an ended App: for each unit one line names its systems with the mean
 *              and the worst time of their runs, so a steady cost has a system and not only a unit.
 *              AC-AVT-ECS-0029 judges the slices of Dissemination chains that share the entity storage alone: one asks
 *              whether an entity lives, another creates one, and no pass carries more than its share for it.
 *
 * @module      ase-ecs
 * @layer       2 (ECS)
 * @design      DSGN_016
 * @category    process/validation/check
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-06
 * @modified    2026-12-24
 * @version     00.00.01.00021 [feat]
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
// The run conditions a module binds to its systems (PLAN_ASE_TICK T.7 point 7, AC-AVT-ECS-0011).
#include <ase/ecs/run_condition.hpp>
// The slice of a call of a sliced system (PLAN_ASE_TICK T.7 point 2, AC-AVT-ECS-0015).
#include <ase/ecs/slice_cursor.hpp>
// The parallel schedule of F2079 (AC-AVT-ECS-0017 to 0023): the lane journal, the level plan and its access rows.
#include <ase/ecs/journal.hpp>
#include <ase/ecs/journal_bulk.hpp>
#include <ase/ecs/pass_state.hpp>
#include <ase/ecs/internal/level_plan.hpp>
#include <ase/ecs/internal/system_access.hpp>
#include <ase/containers/vector.hpp>
#include <entt/core/hashed_string.hpp>
#include <ase/log/log.hpp>
#include <ase/tests/acceptance_core_time.hpp>
#include <ase/tests/acceptance_criterion.hpp>
#include <ase/tests/acceptance_measure.hpp>
#include <ase/tests/acceptance_outcome.hpp>
#include <ase/tests/acceptance_property.hpp>
#include <ase/tests/acceptance_scope.hpp>
#include <ase/tests/acceptance_verdict.hpp>

#include <doctest/doctest.h>

#include <spdlog/sinks/callback_sink.h>
#include <spdlog/spdlog.h>

#include <sched.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace acc = ase::tests::acceptance;
using ase::ecs::Schedule;

namespace {

// The design step of the Kinetic tier (ARCH_ASE_SCHEDULE 2.1, Dynamics 30 Hz, 33 ms) and the contract of ase-physics
// fixed_step.fixed_step_seconds; written here as the design value, never read from the code under judgement.
// The schedules take dt as float (ScheduleRunner): the design step 1/30 s is the float nearest to it, the value of
// ase-physics fixed_step.fixed_step_seconds (1.0f / 30.0f), against which AC-AVT-PHYSICS-0016 judges as well. Written as the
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

/** Counts the lines that carry `part` while it lives, through a callback sink in the logger slot of ase-log. */
class NetLineProbe {
public:
    explicit NetLineProbe(const std::string& part = "TickScheduler") : kept_(ase::log::internal::logger_slot()) {
        auto sink = std::make_shared<spdlog::sinks::callback_sink_mt>([this, part](const spdlog::details::log_msg& msg) {
            const std::string line(msg.payload.data(), msg.payload.size());
            lines_ += line.find(part) != std::string::npos ? 1u : 0u;
        });
        auto logger = std::make_shared<spdlog::logger>("ecs-net-line-probe", sink);
        logger->set_level(spdlog::level::trace);
        ase::log::internal::logger_slot() = logger;
    }
    ~NetLineProbe() { ase::log::internal::logger_slot() = kept_; }
    NetLineProbe(const NetLineProbe&) = delete;
    NetLineProbe& operator=(const NetLineProbe&) = delete;
    uint32_t lines() const { return lines_; }
private:
    std::shared_ptr<spdlog::logger> kept_;
    uint32_t lines_ = 0u;
};

/**
 * AC-AVT-ECS-0016: the lines of the net. A tick of rest_s leaves a rest on the account, one tick of outlier_s follows,
 * then ticks of one step for recover_s. net_lines after every tick is the number of lines the scheduler wrote so far.
 * The scheduler writes nothing but the grip of the net and its release, and no release comes without a grip before it,
 * so the lines are counted by their writer and not by their wording, which the log may shorten. The counter probe
 * (grip_lines) writes that many lines of the grip's form after the outlier: a probe that catches no line at all
 * would stay at 0 and the counter run would not break.
 */
acc::Trace kinetic_net_lines(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    trace.dt = static_cast<float>(DESIGN_STEP_S);
    const float rest_s = required(params, "rest_s");
    const float outlier_s = required(params, "outlier_s");
    const float recover_s = required(params, "recover_s");
    const float grip_lines = required(params, "grip_lines");
    if (!(rest_s >= 0.0f) || !(outlier_s > 0.0f) || !(recover_s > 0.0f) || !(grip_lines >= 0.0f)) {
        return trace;
    }
    NetLineProbe probe;
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    const float step = static_cast<float>(DESIGN_STEP_S);
    const auto record_lines = [&]() { acc::record(trace, "net_lines", static_cast<float>(probe.lines())); };
    tick_once(scheduler, tape, rest_s, false);
    record_lines();
    tick_once(scheduler, tape, outlier_s, false);
    for (float written = 0.0f; written < grip_lines; written += 1.0f) {
        ase::log::warn(ase::log::WRN::CAT::CAPACITY_REACHED, "TickScheduler", "net_line_probe", written, grip_lines);
    }
    record_lines();
    for (double elapsed = 0.0; elapsed < recover_s && !acc::stopped(trace); elapsed += step) {
        tick_once(scheduler, tape, step, false);
        record_lines();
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

/**
 * AC-AVT-ECS-0010: ticks passes of tick_s, as a host on a slow device or back from the background hands them, to the
 * real TickScheduler. A pass brings at most span_max_s (the design bound of the account, 4 s) onto the Kinetic
 * account; only what lies beyond it is dropped (expected: the sum of max(0, tick_s - span_max_s)). span_kept_s after every pass is the larger of the
 * time lost against the books (handed - expected dropped - stepped - account) and the deviation of span_dropped_s()
 * from the expected drop. The counter probe reads stepped time and account before the pass (stale_read): the books
 * then miss a whole pass.
 */
acc::Trace kinetic_span_rest(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float ticks = required(params, "ticks");
    const float span_max_s = required(params, "span_max_s");
    const bool stale_read = required(params, "stale_read") > 0.5f;
    trace.dt = tick_s;
    if (!(tick_s > 0.0f) || !(ticks > 0.0f) || !(span_max_s > 0.0f)) {
        return trace;
    }
    ase::ecs::internal::TickScheduler scheduler;
    Tape tape;
    double handed = 0.0;
    double expected_dropped = 0.0;
    const double span_max = static_cast<double>(span_max_s);
    for (uint32_t i = 0u; i < static_cast<uint32_t>(ticks); ++i) {
        const double stepped_before = tape.kinetic_sum_s;
        const double account_before = scheduler.kinetic_account_s();
        scheduler.tick(tick_s, tape_run, tape_drain, &tape);
        handed += static_cast<double>(tick_s);
        expected_dropped += std::max(0.0, static_cast<double>(tick_s) - span_max);
        const double stepped = stale_read ? stepped_before : tape.kinetic_sum_s;
        const double account = stale_read ? account_before : scheduler.kinetic_account_s();
        const double lost = std::fabs(handed - expected_dropped - stepped - account);
        const double dropped_off = std::fabs(scheduler.span_dropped_s() - expected_dropped);
        acc::record(trace, "span_kept_s", static_cast<float>(std::max(lost, dropped_off)));
    }
    return trace;
}

/** What the cadence probe saw (how often it ticked, the dt it was handed) and every dt its schedule handed out. */
struct CadenceTape {
    uint64_t runs = 0u;
    double dt_sum = 0.0;
    std::vector<double> schedule_dt;  // the dt of every run of Reception, written by CadenceWitnessSystem
};

/** The witness of AC-AVT-ECS-0011: in Reception without a condition, it writes the dt of every run of the schedule. */
class CadenceWitnessSystem : public ase::ecs::System {
public:
    const char* name() const override { return "CadenceWitnessSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        auto* tape = registry.ctx().find<CadenceTape>();
        if (tape == nullptr) {
            return;
        }
        tape->schedule_dt.push_back(static_cast<double>(dt));
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

/** The probe of AC-AVT-ECS-0011: in Reception, once in every tick; it writes what it was handed into the tape. */
class CadenceProbeSystem : public ase::ecs::System {
public:
    const char* name() const override { return "CadenceProbeSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        auto* tape = registry.ctx().find<CadenceTape>();
        if (tape == nullptr) {
            return;
        }
        ++tape->runs;
        tape->dt_sum += static_cast<double>(dt);
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

/**
 * AC-AVT-ECS-0011: a real App with CadenceProbeSystem in Reception and conditions::every_n_ticks(every) bound to it
 * (unbound, the counter probe, leaves it ticking in every tick). After run k of Reception, the probe must have ticked
 * ceil(k / every) times (runs 0, every, 2 every, ...) and have been handed the whole time up to its last tick: the dt
 * of every run of Reception up to and including that run, as CadenceWitnessSystem saw them (the App hands Reception
 * its own frame dt, not tick_s). cadence_off is the larger of the runs it is off and the time it was not handed, in
 * runs of the schedule.
 */
acc::Trace run_condition_cadence(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float ticks = required(params, "ticks");
    const float every = required(params, "every");
    const bool unbound = required(params, "unbound") > 0.5f;
    trace.dt = tick_s;
    if (!(tick_s > 0.0f) || !(ticks > 0.0f) || !(every >= 1.0f)) {
        return trace;
    }
    const auto n = static_cast<uint64_t>(std::lround(every));
    ase::ecs::App app;
    app.registry().ctx().emplace<CadenceTape>();
    app.add_system<CadenceWitnessSystem>(Schedule::Reception);
    app.add_system<CadenceProbeSystem>(Schedule::Reception);
    if (!unbound) {
        ase::ecs::run_if(app, "CadenceProbeSystem", ase::ecs::conditions::every_n_ticks(static_cast<uint32_t>(n)));
    }
    app.startup();
    for (uint64_t tick = 1u; tick <= static_cast<uint64_t>(ticks); ++tick) {
        app.tick(tick_s);
        const auto& tape = app.registry().ctx().get<CadenceTape>();
        const auto k = static_cast<uint64_t>(tape.schedule_dt.size());  // runs of Reception so far
        if (k == 0u) {
            acc::record(trace, "cadence_off", static_cast<float>(tape.runs));
            continue;
        }
        const uint64_t expected_runs = (k + n - 1u) / n;
        const uint64_t last_run = (expected_runs - 1u) * n + 1u;  // runs of Reception up to the probe's last tick
        double expected_dt = 0.0;
        double mean_dt = 0.0;
        for (uint64_t i = 0u; i < k; ++i) {
            expected_dt += i < last_run ? tape.schedule_dt[i] : 0.0;
            mean_dt += tape.schedule_dt[i] / static_cast<double>(k);
        }
        const double runs_off = std::fabs(static_cast<double>(tape.runs) - static_cast<double>(expected_runs));
        const double time_off = mean_dt > 0.0 ? std::fabs(tape.dt_sum - expected_dt) / mean_dt : 1.0;
        acc::record(trace, "cadence_off", static_cast<float>(std::max(runs_off, time_off)));
    }
    app.shutdown();
    return trace;
}

/** What the phase probe of AC-AVT-ECS-0012 saw: the step index of the tick each slow tier ran in. */
struct PhaseTape {
    uint64_t step = 0u;                  // index of the tick being run, one fixed step each
    std::vector<uint64_t> runs[4];       // Tactical, Adaptive, Progressive, Cyclic: the steps they ran in
};

void phase_run(void* user, Schedule schedule, float dt) {
    (void)dt;
    auto* tape = static_cast<PhaseTape*>(user);
    // the first schedule of each slow tier marks one run of that tier
    const Schedule first[4] = {Schedule::Perception, Schedule::Deliberation, Schedule::Modulation,
                               Schedule::Dissemination};
    for (size_t t = 0; t < 4; ++t) {
        if (schedule == first[t]) {
            tape->runs[t].push_back(tape->step);
        }
    }
}

void phase_drain(void* user) {
    (void)user;
}

/**
 * AC-AVT-ECS-0012: the real TickScheduler from reset(), ticked one fixed step at a time. PLAN_ASE_TICK T.2 point 4
 * sets the phase: Tactical runs in the steps 0, 3, 6, ...; Adaptive 1, 7, 13, ...; Progressive 2, 17, 32, ...;
 * Cyclic 4, 34, 64, ... After every step, phase_off is the number of slow-tier runs off that grid in this step
 * (a run where none is due, a due run missing) plus 1 when two slow tiers ran in the same step. The counter probe
 * lays every tier on its grid from step 0, as an account starting at 0 would: all four meet in step 0.
 */
acc::Trace tier_phase(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float steps = required(params, "steps");
    const bool unstaggered = required(params, "unstaggered") > 0.5f;
    const float step_s = static_cast<float>(DESIGN_STEP_S);
    trace.dt = step_s;
    if (!(steps > 0.0f)) {
        return trace;
    }
    // the design grid of PLAN_ASE_TICK T.2 point 4: offset and interval in fixed steps
    const uint64_t offset[4] = {0u, 1u, 2u, 4u};
    const uint64_t every[4] = {3u, 6u, 15u, 30u};
    ase::ecs::internal::TickScheduler scheduler;
    PhaseTape tape;
    for (uint64_t s = 0u; s < static_cast<uint64_t>(steps); ++s) {
        tape.step = s;
        size_t before[4];
        for (size_t t = 0; t < 4; ++t) {
            before[t] = tape.runs[t].size();
        }
        if (unstaggered) {
            for (size_t t = 0; t < 4; ++t) {
                if (s % every[t] == 0u) {
                    tape.runs[t].push_back(s);
                }
            }
        } else {
            scheduler.tick(step_s, phase_run, phase_drain, &tape);
        }
        uint64_t off = 0u;
        uint64_t ran = 0u;
        for (size_t t = 0; t < 4; ++t) {
            const uint64_t here = static_cast<uint64_t>(tape.runs[t].size() - before[t]);
            const uint64_t due = (s >= offset[t] && (s - offset[t]) % every[t] == 0u) ? 1u : 0u;
            off += here > due ? here - due : due - here;
            ran += here > 0u ? 1u : 0u;
        }
        off += ran > 1u ? 1u : 0u;
        acc::record(trace, "phase_off", static_cast<float>(off));
    }
    return trace;
}

/** What the round trip of AC-AVT-ECS-0013 holds: one question through the hub and its answer. */
struct RoundTape {
    bool question = false;  // asked by the asker, not yet taken
    bool taken = false;     // taken by the taker, not yet answered
    bool answer = false;    // answered, not yet read by the asker
    bool open = false;      // the asker's question waits for its answer
    uint64_t missed = 0u;   // asker runs that found their question of the run before unanswered
    uint64_t asked = 0u;    // asker runs
};

/** The asker: in Dissemination (Cyclic, 1 Hz) as PhytomerRayHubPubSystem; reads its answer, then asks again. */
class RoundAskerSystem : public ase::ecs::System {
public:
    const char* name() const override { return "RoundAskerSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto* tape = registry.ctx().find<RoundTape>();
        if (tape == nullptr) {
            return;
        }
        if (tape->answer) {
            tape->answer = false;
            tape->open = false;
        }
        if (tape->open) {
            ++tape->missed;
        }
        tape->question = true;
        tape->open = true;
        ++tape->asked;
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

/** The taker: in Reception (every tick) as SpatialHubRaySystem; takes the question off the hub. */
class RoundTakerSystem : public ase::ecs::System {
public:
    const char* name() const override { return "RoundTakerSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto* tape = registry.ctx().find<RoundTape>();
        if (tape == nullptr || !tape->question) {
            return;
        }
        tape->question = false;
        tape->taken = true;
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

/** The answerer: in Regulation (Progressive, 2 Hz) as SpatialRayHubPubSystem; files the answer of a taken question. */
class RoundAnswererSystem : public ase::ecs::System {
public:
    const char* name() const override { return "RoundAnswererSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto* tape = registry.ctx().find<RoundTape>();
        if (tape == nullptr || !tape->taken) {
            return;
        }
        tape->taken = false;
        tape->answer = true;
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

/**
 * AC-AVT-ECS-0013: a real App ticked with tick_s, the round trip of ase-phytomer and ase-spatial through the hub:
 * the asker in Dissemination asks, the taker in Reception takes the question, the answerer in Regulation answers,
 * and the asker reads the answer in its next run. After every tick, round_missed is the count of asker runs that
 * found the question of their run before unanswered. The counter probe leaves the taker out: no question is ever
 * taken, so every asker run from the second on misses its answer.
 */
acc::Trace hub_round_trip(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const bool no_taker = required(params, "no_taker") > 0.5f;
    trace.dt = tick_s;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f)) {
        return trace;
    }
    ase::ecs::App app;
    app.registry().ctx().emplace<RoundTape>();
    app.add_system<RoundAskerSystem>(Schedule::Dissemination);
    if (!no_taker) {
        app.add_system<RoundTakerSystem>(Schedule::Reception);
    }
    app.add_system<RoundAnswererSystem>(Schedule::Regulation);
    app.startup();
    for (double elapsed = 0.0; elapsed < static_cast<double>(seconds); elapsed += static_cast<double>(tick_s)) {
        app.tick(tick_s);
        acc::record(trace, "round_missed", static_cast<float>(app.registry().ctx().get<RoundTape>().missed));
    }
    app.shutdown();
    return trace;
}

/**
 * AC-AVT-ECS-0014: a real App whose registry is filled to its entity mask but for `live_room` places before its
 * start; it starts and ticks `ticks` passes of tick_s. created is the growth of the in-use count of the entity
 * storage (free_list) over the start and the ticks, counted before the shutdown: the shutdown watch, the timing,
 * tick and module timing rows the App lays itself. The counter probe leaves 16 places: the rows fit and are laid.
 */
acc::Trace app_space_full(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float room = required(params, "live_room");
    const float tick_s = required(params, "tick_s");
    const float ticks = required(params, "ticks");
    trace.dt = 1.0f;
    if (std::isnan(room) || !(tick_s > 0.0f) || !(ticks >= 1.0f)) {
        return trace;
    }
    using Entity = ase::ecs::Registry::entity_type;
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    while (acc::live_room_of(registry) > static_cast<std::size_t>(room)) {
        (void)registry.create();
    }
    const std::size_t before = registry.storage<Entity>().free_list();
    app.startup();
    for (uint32_t i = 0u; i < static_cast<uint32_t>(ticks); ++i) {
        app.tick(tick_s);
    }
    const std::size_t in_use = registry.storage<Entity>().free_list();
    app.shutdown();
    acc::record(trace, "created", in_use > before ? static_cast<float>(in_use - before) : 0.0f);
    return trace;
}

/** One run of a Dissemination system of AC-AVT-ECS-0015, in the order the App ran it. */
struct SliceEvent {
    uint32_t system = 0u;  // the plain system N (SliceWorkSystem), or SLICE_SET_ID for the sliced SliceSetSystem
    uint32_t first = 0u;   // sliced system: first element of the part this call worked
    uint32_t last = 0u;    // sliced system: one past the last element of the part
    uint64_t pass = 0u;    // the pass (call of App::tick) it ran in
};

/** What the Dissemination systems of AC-AVT-ECS-0015 write into the registry context. */
struct SliceTape {
    float cost_us = 0.0f;    // the work of one plain system per run, microseconds
    float set_us = 0.0f;     // the work of the sliced system over its whole set, microseconds
    uint32_t set_size = 0u;  // the elements of the set of the sliced system
    uint64_t pass = 0u;      // the pass being ticked
    std::vector<SliceEvent> events;
};

/** The id the sliced system carries in SliceEvent::system. */
constexpr uint32_t SLICE_SET_ID = 0xFFFFFFFFu;

/** The shape of the world of AC-AVT-ECS-0015: units of plain systems in one schedule, one sliced system between. */
constexpr uint32_t SLICE_UNITS = 10u;
constexpr uint32_t SLICE_UNIT_SYSTEMS = 4u;
constexpr uint32_t SLICE_PLAIN = SLICE_UNITS * SLICE_UNIT_SYSTEMS;
constexpr uint32_t SLICE_SET_AFTER = SLICE_PLAIN / 2u;  // the sliced system stands after this many plain systems

/** Work for 'us' microseconds of wall time, as a system that computes its set does: the App measures what it takes. */
void spin_us(double us) {
    const auto begin = std::chrono::steady_clock::now();
    while (std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count() < us) {
    }
}

/** A plain Dissemination system of a unit: it works cost_us per run, once per interval of its tier. */
template <uint32_t N>
class SliceWorkSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto* tape = registry.ctx().find<SliceTape>();
        if (tape == nullptr) {
            return;
        }
        tape->events.push_back(SliceEvent{N, 0u, 0u, tape->pass});
        spin_us(static_cast<double>(tape->cost_us));
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "SliceWorkSystem" + std::to_string(N);
        return text;
    }
};

/**
 * The sliced Dissemination system of a unit with a large set (the chunks of the terrain, ase-terrain
 * TerrainHubSmplPubSystem): it declares itself sliced, and each call works the part of its set the App hands it, so
 * every element is worked once per interval and the work of one call is the part of the whole.
 */
class SliceSetSystem : public ase::ecs::System {
public:
    const char* name() const override { return "SliceSetSystem"; }
    void on_start(ase::ecs::Registry& registry) override { ase::ecs::declare_sliced(registry, name()); }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto* tape = registry.ctx().find<SliceTape>();
        if (tape == nullptr || tape->set_size == 0u) {
            return;
        }
        const ase::ecs::SystemSliceCursor cursor = ase::ecs::slice_of(registry);
        const auto first = static_cast<uint32_t>(static_cast<uint64_t>(tape->set_size) * cursor.slice / cursor.slices);
        const auto last =
            static_cast<uint32_t>(static_cast<uint64_t>(tape->set_size) * (cursor.slice + 1u) / cursor.slices);
        tape->events.push_back(SliceEvent{SLICE_SET_ID, first, last, tape->pass});
        spin_us(static_cast<double>(tape->set_us) * static_cast<double>(last - first) /
                static_cast<double>(tape->set_size));
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

/** Lays plain system N in the schedule: the sliced system stands before system SLICE_SET_AFTER, in a unit of its own. */
template <uint32_t N>
void lay_slice_system(ase::ecs::App& app) {
    if constexpr (N == SLICE_SET_AFTER) {
        app.set_source("slice-unit-set");
        app.add_system<SliceSetSystem>(Schedule::Dissemination);
    }
    app.set_source("slice-unit-" + std::to_string(N / SLICE_UNIT_SYSTEMS));
    app.add_system<SliceWorkSystem<N>>(Schedule::Dissemination);
}

template <uint32_t... N>
void lay_slice_systems(ase::ecs::App& app, std::integer_sequence<uint32_t, N...>) {
    (lay_slice_system<N>(app), ...);
}

/**
 * The law of one interval of Dissemination, in seconds of work off it (0 when it holds): the work of the heaviest
 * pass above share_s, plus the work of every plain system that did not run exactly once, plus that of every plain
 * system that ran before a system that stands before it in the schedule, plus the share of the work of the sliced
 * system whose elements were not each worked exactly once. Events are those of one interval, in run order.
 */
double interval_off_s(const std::vector<SliceEvent>& events, size_t from, size_t to, double share_s, double cost_s,
                      double set_s, uint32_t set_size) {
    std::map<uint64_t, double> pass_work;
    std::vector<uint32_t> counts(SLICE_PLAIN, 0u);
    std::vector<uint32_t> covered(set_size, 0u);
    double order_off = 0.0;
    int64_t last_plain = -1;
    for (size_t i = from; i < to; ++i) {
        const SliceEvent& event = events[i];
        if (event.system == SLICE_SET_ID) {
            for (uint32_t e = event.first; e < event.last && e < set_size; ++e) {
                ++covered[e];
            }
            pass_work[event.pass] += set_s * static_cast<double>(event.last - event.first) / static_cast<double>(set_size);
            continue;
        }
        ++counts[event.system];
        pass_work[event.pass] += cost_s;
        if (static_cast<int64_t>(event.system) <= last_plain) {
            order_off += cost_s;
        }
        last_plain = static_cast<int64_t>(event.system);
    }
    double heaviest = 0.0;
    for (const auto& entry : pass_work) {
        heaviest = std::max(heaviest, entry.second);
    }
    double off = std::max(0.0, heaviest - share_s) + order_off;
    for (uint32_t count : counts) {
        off += count == 1u ? 0.0 : cost_s;
    }
    for (uint32_t count : covered) {
        off += count == 1u ? 0.0 : set_s / static_cast<double>(set_size);
    }
    return off;
}

/**
 * AC-AVT-ECS-0015: a real App driving a running world (APP_LIFE_HOST, the embedded host of Vivarium) with the
 * Dissemination of the Cyclic tier laid by SLICE_PLAIN plain systems in SLICE_UNITS units and one sliced system
 * of set_size elements, ticked in passes of tick_s for seconds. Each interval of the tier (from one run of system 0
 * to the next) must hold the law of interval_off_s: no pass carries more Dissemination work than share_ms, the
 * Cyclic share of the pass budget in the cadence catalogue, and every system and element is worked exactly once, in
 * the order of the schedule. slice_off_s is the seconds of work off the law, once per complete interval. The counter
 * probe (unsliced) drives the same world as an App that owns its process and ticks it: it keeps the whole second in
 * one pass, the burst of 2026-12-10 06:07.
 */
acc::Trace dissemination_slices(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const float cost_us = required(params, "cost_us");
    const float set_us = required(params, "set_us");
    const float set_size = required(params, "set_size");
    const float share_ms = required(params, "share_ms");
    const bool unsliced = required(params, "unsliced") > 0.5f;
    trace.dt = 1.0f;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f) || !(cost_us > 0.0f) || !(set_us > 0.0f) || !(set_size >= 1.0f) ||
        !(share_ms > 0.0f)) {
        return trace;
    }
    const auto elements = static_cast<uint32_t>(std::lround(set_size));
    auto app = unsliced ? std::make_unique<ase::ecs::App>() : std::make_unique<ase::ecs::App>(ase::ecs::APP_LIFE_HOST);
    SliceTape& tape = app->registry().ctx().emplace<SliceTape>();
    tape.cost_us = cost_us;
    tape.set_us = set_us;
    tape.set_size = elements;
    lay_slice_systems(*app, std::make_integer_sequence<uint32_t, SLICE_PLAIN>{});
    app->startup();
    for (double elapsed = 0.0; elapsed < static_cast<double>(seconds); elapsed += static_cast<double>(tick_s)) {
        ++tape.pass;
        app->tick(tick_s);
    }
    // the intervals: from one run of system 0 to the next; the last one is still running and is not judged
    std::vector<size_t> starts;
    for (size_t i = 0; i < tape.events.size(); ++i) {
        if (tape.events[i].system == 0u) {
            starts.push_back(i);
        }
    }
    const double cost_s = static_cast<double>(cost_us) * 1.0e-6;
    const double set_s = static_cast<double>(set_us) * 1.0e-6;
    const double share_s = static_cast<double>(share_ms) * 1.0e-3;
    for (size_t k = 0; k + 1u < starts.size(); ++k) {
        const double off = interval_off_s(tape.events, starts[k], starts[k + 1u], share_s, cost_s, set_s, elements);
        acc::record(trace, "slice_off_s", static_cast<float>(off));
        // AN INTERVAL OFF THE LAW NAMES ITS PASSES (B3495): the verdict gives only the seconds off; this line gives
        // every pass of the interval with its plain systems and the parts [first, last) of the set, so the slice
        // that ran twice or never is read from the run record of the hook, not guessed. A measurement only.
        if (off > 0.0) {
            std::string passes;
            uint64_t pass = 0u;
            for (size_t i = starts[k]; i < starts[k + 1u]; ++i) {
                const SliceEvent& event = tape.events[i];
                if (event.pass != pass) {
                    pass = event.pass;
                    passes += " | pass " + std::to_string(pass) + ":";
                }
                passes += event.system == SLICE_SET_ID
                              ? " set[" + std::to_string(event.first) + "," + std::to_string(event.last) + ")"
                              : " " + std::to_string(event.system);
            }
            ase::log::info("[AC-AVT-ECS-0015] tick_s {} cost_us {} interval {} off {:.7f}:{}", tick_s, cost_us, k, off,
                           passes);
        }
    }
    // a run too short to hold two complete intervals judges nothing, and a scenario that judges nothing is red
    if (starts.size() < 3u) {
        acc::record(trace, "slice_off_s", 1.0f);
    }
    app->shutdown();
    return trace;
}

/** The systems of AC-AVT-ECS-0027 that the counter probe keeps from running, asked by the run condition of each. */
struct SliceSilence {
    std::vector<bool> silent = std::vector<bool>(SLICE_PLAIN, false);
};

/** The run condition of plain system node.value: it runs unless the counter probe silenced it. */
bool slice_not_silent(ase::ecs::Registry& registry, ase::ecs::RunConditionNode& node,
                      ase::containers::Vector<ase::ecs::RunConditionNode>& nodes) {
    (void)nodes;
    const auto* silence = registry.ctx().find<SliceSilence>();
    return silence == nullptr || !silence->silent[static_cast<size_t>(node.value)];
}

/** Lays plain system N: the places [first, first + systems) form one chain, each system after the one before it. */
template <uint32_t N>
void lay_chain_system(ase::ecs::App& app, uint32_t first, uint32_t systems) {
    if (N > first && N < first + systems) {
        const std::string before = "SliceWorkSystem" + std::to_string(N - 1u);
        app.add_system_with<SliceWorkSystem<N>>(Schedule::Dissemination).run_after(before.c_str());
    } else {
        app.add_system<SliceWorkSystem<N>>(Schedule::Dissemination);
    }
    ase::ecs::RunConditionNode node;
    node.ask = slice_not_silent;
    node.value = N;
    ase::ecs::RunCondition condition;
    condition.nodes.push_back(node);
    const std::string name = "SliceWorkSystem" + std::to_string(N);
    ase::ecs::run_if(app, name.c_str(), condition);
}

template <uint32_t... N>
void lay_chain_systems(ase::ecs::App& app, uint32_t first, uint32_t systems, std::integer_sequence<uint32_t, N...>) {
    (lay_chain_system<N>(app, first, systems), ...);
}

/**
 * AC-AVT-ECS-0027: a real App driving a running world (APP_LIFE_HOST) with SLICE_PLAIN systems of equal work in
 * Dissemination, chain_systems of them one chain that has to run in one pass, chain_first systems before it. Ticked in
 * passes of tick_s for seconds. empty_passes is, once per complete interval, the count of passes between the first
 * and the last pass that ran a system of Dissemination in which none ran. The counter probe (silent_pass) keeps the
 * systems of one pass between them from running once the first interval is complete: that pass is empty in the App.
 */
acc::Trace dissemination_gaps(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const float cost_us = required(params, "cost_us");
    const float first_f = required(params, "chain_first");
    const float systems_f = required(params, "chain_systems");
    const bool silent_pass = required(params, "silent_pass") > 0.5f;
    trace.dt = 1.0f;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f) || !(cost_us > 0.0f) || !(first_f >= 1.0f) || !(systems_f >= 1.0f) ||
        first_f + systems_f > static_cast<float>(SLICE_PLAIN)) {
        return trace;
    }
    auto app = std::make_unique<ase::ecs::App>(ase::ecs::APP_LIFE_HOST);
    SliceTape& tape = app->registry().ctx().emplace<SliceTape>();
    SliceSilence& silence = app->registry().ctx().emplace<SliceSilence>();
    tape.cost_us = cost_us;
    app->set_source("slice-chain-unit");
    lay_chain_systems(*app, static_cast<uint32_t>(std::lround(first_f)), static_cast<uint32_t>(std::lround(systems_f)),
                      std::make_integer_sequence<uint32_t, SLICE_PLAIN>{});
    app->startup();
    std::vector<size_t> starts;  // the first event of every interval: a run of system 0
    size_t read = 0u;
    uint32_t judged = 0u;
    for (double elapsed = 0.0; elapsed < static_cast<double>(seconds) && !acc::stopped(trace);
         elapsed += static_cast<double>(tick_s)) {
        ++tape.pass;
        app->tick(tick_s);
        for (; read < tape.events.size(); ++read) {
            if (tape.events[read].system != 0u) {
                continue;
            }
            starts.push_back(read);
            if (starts.size() < 2u) {
                continue;
            }
            // the interval before this run of system 0 is complete: its passes in order, with the systems of each
            std::map<uint64_t, std::vector<uint32_t>> passes;
            for (size_t i = starts[starts.size() - 2u]; i < read; ++i) {
                passes[tape.events[i].pass].push_back(tape.events[i].system);
            }
            const uint64_t span = passes.rbegin()->first - passes.begin()->first + 1u;
            const uint64_t empty = span - static_cast<uint64_t>(passes.size());
            if (silent_pass && judged == 0u) {
                // the pass in the middle of the first interval; its systems stay silent from here on, and the
                // interval that names it is not judged
                auto middle = passes.begin();
                std::advance(middle, static_cast<std::ptrdiff_t>(passes.size() / 2u));
                for (const uint32_t system : middle->second) {
                    silence.silent[system] = system != 0u;
                }
            } else {
                acc::record(trace, "empty_passes", static_cast<float>(empty));
            }
            ++judged;
            if (empty > 0u) {
                std::string named;
                for (const auto& entry : passes) {
                    named += " " + std::to_string(entry.first) + ":" + std::to_string(entry.second.size());
                }
                ase::log::info("[AC-AVT-ECS-0027] chain of {} after {} systems, {} empty pass(es), pass:systems{}",
                               systems_f, first_f, empty, named);
            }
        }
    }
    // a run too short to hold two complete intervals judges nothing, and a scenario that judges nothing is red
    if (judged < 2u && !acc::stopped(trace)) {
        acc::record(trace, "empty_passes", 1.0f);
    }
    app->shutdown();
    return trace;
}

/** The most chains of AC-AVT-ECS-0029, two systems each: the 40 systems of AC-AVT-ECS-0015. */
constexpr uint32_t GLUE_CHAINS = 20u;

/** What chain N wrote of itself: its own component, so the record joins no two chains. */
template <uint32_t N>
struct GlueRun {
    float cost_us = 0.0f;   // the work of each of its two systems per run
    uint32_t heads = 0u;    // runs of its head since the start
    uint32_t tails = 0u;    // runs of its tail since the start
};

/** The mark of the entities chain N creates. */
template <uint32_t N>
struct GlueBorn {
    uint32_t chain = N;
};

/** The one storage every chain of the counter probe shares: the heads read it, the tails write it. */
struct GlueShared {
    uint32_t value = 0u;
};

/** The head of chain N: it asks whether an entity lives, and shares nothing else with another chain. */
template <uint32_t N>
class GlueHeadSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry.storage<GlueRun<N>>(); }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        for (auto [entity, run] : registry.view<GlueRun<N>>().each()) {
            run.heads += registry.valid(entity) ? 1u : 0u;
            spin_us(static_cast<double>(run.cost_us));
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "GlueHeadSystem" + std::to_string(N);
        return text;
    }
};

/** The tail of chain N: it creates one entity with the mark of its own chain. */
template <uint32_t N>
class GlueTailSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry.storage<GlueBorn<N>>(); }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        for (auto [entity, run] : registry.view<GlueRun<N>>().each()) {
            (void)entity;
            run.tails += 1u;
            spin_us(static_cast<double>(run.cost_us));
        }
        const auto born = registry.create();
        registry.emplace<GlueBorn<N>>(born);
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "GlueTailSystem" + std::to_string(N);
        return text;
    }
};

/** The head of chain N of the counter probe: it reads the storage every tail writes. */
template <uint32_t N>
class GlueKeyHeadSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry.storage<GlueRun<N>>(); }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        const auto shared = registry.view<GlueShared>();
        for (auto [entity, run] : registry.view<GlueRun<N>>().each()) {
            run.heads += shared.contains(entity) ? 1u : 0u;
            spin_us(static_cast<double>(run.cost_us));
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "GlueKeyHeadSystem" + std::to_string(N);
        return text;
    }
};

/** The tail of chain N of the counter probe: it writes the storage every head reads. */
template <uint32_t N>
class GlueKeyTailSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry.storage<GlueShared>(); }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        for (auto [entity, run] : registry.view<GlueRun<N>>().each()) {
            run.tails += 1u;
            registry.patch<GlueShared>(entity, [](GlueShared& shared) { shared.value += 1u; });
            spin_us(static_cast<double>(run.cost_us));
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "GlueKeyTailSystem" + std::to_string(N);
        return text;
    }
};

/** Lays the heads of the first `chains` chains, every head before every tail. */
template <uint32_t... N>
void lay_glue_heads(ase::ecs::App& app, uint32_t chains, bool shared_key, std::integer_sequence<uint32_t, N...>) {
    ((N < chains ? (shared_key ? (void)app.add_system<GlueKeyHeadSystem<N>>(Schedule::Dissemination)
                               : (void)app.add_system<GlueHeadSystem<N>>(Schedule::Dissemination))
                 : (void)0),
     ...);
}

/** Lays the tails of the first `chains` chains, each after the head of its own chain. */
template <uint32_t... N>
void lay_glue_tails(ase::ecs::App& app, uint32_t chains, bool shared_key, std::integer_sequence<uint32_t, N...>) {
    ((N < chains
          ? (shared_key ? (void)app.add_system_with<GlueKeyTailSystem<N>>(Schedule::Dissemination)
                              .run_after(("GlueKeyHeadSystem" + std::to_string(N)).c_str())
                        : (void)app.add_system_with<GlueTailSystem<N>>(Schedule::Dissemination)
                              .run_after(("GlueHeadSystem" + std::to_string(N)).c_str()))
          : (void)0),
     ...);
}

/** Lays the record of every chain on one entity. */
template <uint32_t... N>
void lay_glue_runs(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, float cost_us,
                   std::integer_sequence<uint32_t, N...>) {
    (registry.emplace<GlueRun<N>>(entity, GlueRun<N>{cost_us, 0u, 0u}), ...);
}

/** The runs of every chain since the start: the head of chain N at 2 N, its tail at 2 N + 1. */
template <uint32_t... N>
std::vector<uint32_t> glue_runs(const ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity,
                                std::integer_sequence<uint32_t, N...>) {
    std::vector<uint32_t> runs;
    ((runs.push_back(registry.get<GlueRun<N>>(entity).heads), runs.push_back(registry.get<GlueRun<N>>(entity).tails)),
     ...);
    return runs;
}

/**
 * AC-AVT-ECS-0029: a real App driving a running world (APP_LIFE_HOST) with `chains` chains of two systems in
 * Dissemination, all heads registered before all tails. A head asks whether an entity lives, a tail creates one; the
 * chains share nothing else. Ticked in passes of tick_s for seconds. glue_off_s is, once per complete interval (from
 * one run of the first head to the next), the work of the heaviest pass above share_ms, plus the work of every system
 * that did not run exactly once and of every tail that ran without its head before it. The counter probe (shared_key)
 * gives the same chains one data storage every head reads and every tail writes: its order holds them in one pass.
 */
acc::Trace dissemination_entity_chains(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float tick_s = required(params, "tick_s");
    const float seconds = required(params, "seconds");
    const float cost_us = required(params, "cost_us");
    const float chains_f = required(params, "chains");
    const float share_ms = required(params, "share_ms");
    const bool shared_key = required(params, "shared_key") > 0.5f;
    trace.dt = 1.0f;
    if (!(tick_s > 0.0f) || !(seconds > 0.0f) || !(cost_us > 0.0f) || !(share_ms > 0.0f) || !(chains_f >= 1.0f) ||
        chains_f > static_cast<float>(GLUE_CHAINS)) {
        return trace;
    }
    const auto chains = static_cast<uint32_t>(std::lround(chains_f));
    constexpr auto EVERY = std::make_integer_sequence<uint32_t, GLUE_CHAINS>{};
    auto app = std::make_unique<ase::ecs::App>(ase::ecs::APP_LIFE_HOST);
    ase::ecs::Registry& registry = app->registry();
    const auto record = registry.create();
    registry.emplace<GlueShared>(record);
    lay_glue_runs(registry, record, cost_us, EVERY);
    app->set_source("glue-chain-unit");
    lay_glue_heads(*app, chains, shared_key, std::make_integer_sequence<uint32_t, GLUE_CHAINS>{});
    lay_glue_tails(*app, chains, shared_key, std::make_integer_sequence<uint32_t, GLUE_CHAINS>{});
    app->startup();
    const double cost_s = static_cast<double>(cost_us) * 1.0e-6;
    const double share_s = static_cast<double>(share_ms) * 1.0e-3;
    std::vector<uint32_t> before = glue_runs(registry, record, EVERY);
    std::vector<uint32_t> counts(before.size(), 0u);  // runs of every system in the interval being ticked
    double heaviest = 0.0;
    double order_off = 0.0;
    std::string passes;
    uint32_t starts = 0u;
    uint32_t pass = 0u;
    for (double elapsed = 0.0; elapsed < static_cast<double>(seconds) && !acc::stopped(trace);
         elapsed += static_cast<double>(tick_s)) {
        ++pass;
        app->tick(tick_s);
        const std::vector<uint32_t> now = glue_runs(registry, record, EVERY);
        if (now[0] != before[0]) {
            if (starts > 0u) {
                double off = std::max(0.0, heaviest - share_s) + order_off;
                for (uint32_t s = 0u; s < 2u * chains; ++s) {
                    off += counts[s] == 1u ? 0.0 : cost_s;
                }
                acc::record(trace, "glue_off_s", static_cast<float>(off));
                if (off > 0.0) {
                    ase::log::info("[AC-AVT-ECS-0029] {} chains of 2 x {} us, share {} ms, off {:.7f}, pass:systems{}",
                                   chains, cost_us, share_ms, off, passes);
                }
            }
            ++starts;
            counts.assign(counts.size(), 0u);
            heaviest = 0.0;
            order_off = 0.0;
            passes.clear();
        }
        uint32_t ran = 0u;
        for (uint32_t s = 0u; s < 2u * chains; ++s) {
            counts[s] += now[s] - before[s];
            ran += now[s] - before[s];
        }
        for (uint32_t n = 0u; n < chains; ++n) {
            order_off += now[2u * n + 1u] > now[2u * n] ? cost_s : 0.0;
        }
        heaviest = std::max(heaviest, static_cast<double>(ran) * cost_s);
        if (ran > 0u) {
            passes += " " + std::to_string(pass) + ":" + std::to_string(ran);
        }
        before = now;
    }
    // a run too short to hold two complete intervals judges nothing, and a scenario that judges nothing is red
    if (starts < 3u && !acc::stopped(trace)) {
        acc::record(trace, "glue_off_s", 1.0f);
    }
    app->shutdown();
    return trace;
}

// THE PARALLEL SCHEDULE (F2079, ARCH_ASE_SCHEDULE 6.1a, criteria AC-AVT-ECS-0017 to 0023, register F2093). Every
// scenario below drives the real level plan, the real App and its lanes, and judges what the model of 6.1a demands:
// one level per schedule, the same state on one lane, on every lane and in another order, the cores used, the
// journal, no hidden coupling and no storage laid in a pass. They are written by the testing instance; the session
// whose work they judge never writes them.

/** The first hash the planted rows of AC-AVT-ECS-0017 give their storages: one storage per system, 0x1000 + k. */
constexpr uint32_t PLAN_STORAGE = 0x1000u;

/**
 * AC-AVT-ECS-0017: the real level plan (internal::build_level_plan) of n_systems systems that each own one component
 * type and read the type of their neighbour from the pass start, no run_after between them. levels_over_one is the
 * count of levels above one. The counter probe makes system 1 write the type system 0 owns as well: two writers of one
 * type must stand in two levels.
 */
/** The id of the new state of a planted storage id, the way pass_state.hpp names it (type hash ^ "ase.next"). */
uint32_t next_state_of(uint32_t storage) {
    return storage ^ static_cast<uint32_t>(entt::hashed_string::value("ase.next"));
}

acc::Trace schedule_one_level(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const bool double_writers = required(params, "double_writers") > 0.5f;
    trace.dt = 1.0f;
    if (!(systems_f >= 2.0f)) {
        return trace;
    }
    const auto n = static_cast<uint32_t>(std::lround(systems_f));
    std::vector<uint32_t> pool;
    std::vector<ase::ecs::internal::SystemAccessRow> rows(n);
    for (uint32_t k = 0u; k < n; ++k) {
        ase::ecs::internal::SystemAccessRow& row = rows[k];
        row.name = k + 1u;
        row.first = static_cast<uint32_t>(pool.size());
        pool.push_back(PLAN_STORAGE + (k + 1u) % n);  // reads the type of its neighbour, from the pass start
        row.reads = 1u;
        // writes the new state of the type it owns (T@next, pass_state.hpp new_state_id): a reader of the type reads
        // the pass start and shares no id with it (P1105 B1; physics 2026-12-18 18:21)
        pool.push_back(next_state_of(PLAN_STORAGE + k));
        row.writes = 1u;
        if (double_writers && k == 1u) {
            pool.push_back(next_state_of(PLAN_STORAGE));  // the counter probe: a second writer of system 0's new state
            row.writes = 2u;
        }
    }
    ase::containers::Vector<ase::ecs::internal::LevelPlanInput> inputs(n);
    for (uint32_t k = 0u; k < n; ++k) {
        inputs[k].name = rows[k].name;
        inputs[k].row = &rows[k];
    }
    const ase::ecs::internal::LevelPlan plan = ase::ecs::internal::build_level_plan(inputs, pool.data());
    acc::record(trace, "levels_over_one", plan.levels > 0u ? static_cast<float>(plan.levels - 1u) : 0.0f);
    return trace;
}

/**
 * AC-AVT-ECS-0024: n_systems systems of one converted unit, each owning its type and reading a type none of them writes, chained
 * by run_after (system k after system k-1) as a unit registers them before its conversion. levels_over_one is the count
 * of levels build_level_plan forms minus one: a converted row waits on no run_after edge (ARCH_ASE_SCHEDULE 6.1a rule
 * 11, P1105 B2), so the chain collapses to one level. The counter probe (converted 0) keeps the rows unconverted: the
 * same edges then order n_systems levels.
 */
acc::Trace converted_unit_one_level(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const bool converted = required(params, "converted") > 0.5f;
    trace.dt = 1.0f;
    if (!(systems_f >= 2.0f)) {
        return trace;
    }
    const auto n = static_cast<uint32_t>(std::lround(systems_f));
    std::vector<uint32_t> pool;
    std::vector<ase::ecs::internal::SystemAccessRow> rows(n);
    for (uint32_t k = 0u; k < n; ++k) {
        ase::ecs::internal::SystemAccessRow& row = rows[k];
        row.name = k + 1u;
        row.flags = converted ? ase::ecs::internal::ACCESS_CONVERTED : 0u;
        row.first = static_cast<uint32_t>(pool.size());
        // reads a type no system of the unit writes: a converted unit has no plain write another of its systems reads
        // (gen_system_access.py mark_converted), so only the run_after edges could order the chain
        pool.push_back(PLAN_STORAGE + n);
        row.reads = 1u;
        pool.push_back(PLAN_STORAGE + k);  // writes the type it owns
        row.writes = 1u;
    }
    ase::containers::Vector<ase::ecs::internal::LevelPlanInput> inputs(n);
    for (uint32_t k = 0u; k < n; ++k) {
        inputs[k].name = rows[k].name;
        inputs[k].row = &rows[k];
        if (k > 0u) {
            inputs[k].after.push_back(rows[k - 1u].name);  // run_after the system before it
        }
    }
    const ase::ecs::internal::LevelPlan plan = ase::ecs::internal::build_level_plan(inputs, pool.data());
    acc::record(trace, "levels_over_one", plan.levels > 0u ? static_cast<float>(plan.levels - 1u) : 0.0f);
    return trace;
}

/** The tick every pass of the parallel scenarios is handed: one Dynamics run of the design step. */
constexpr float PASS_TICK_S = 1.0f / 30.0f;

/** The cores the calling thread may run on, the rule the lane pool counts its lanes by (level_pool.cpp). */
uint32_t affinity_cores() {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) != 0) {
        return 1u;
    }
    const int count = CPU_COUNT(&set);
    return count > 0 ? static_cast<uint32_t>(count) : 1u;
}

/** Pins the calling thread to its first core while it lives, so an App made inside runs on one lane. */
class OneLane {
public:
    explicit OneLane(bool pin) {
        CPU_ZERO(&kept_);
        pinned_ = pin && sched_getaffinity(0, sizeof(kept_), &kept_) == 0;
        if (!pinned_) {
            return;
        }
        cpu_set_t one;
        CPU_ZERO(&one);
        for (int core = 0; core < CPU_SETSIZE; ++core) {
            if (CPU_ISSET(core, &kept_)) {
                CPU_SET(core, &one);
                break;
            }
        }
        pinned_ = sched_setaffinity(0, sizeof(one), &one) == 0;
    }
    ~OneLane() {
        if (pinned_) {
            (void)sched_setaffinity(0, sizeof(kept_), &kept_);
        }
    }
    OneLane(const OneLane&) = delete;
    OneLane& operator=(const OneLane&) = delete;

private:
    cpu_set_t kept_;
    bool pinned_ = false;
};

/** Seconds of a clock. */
double clock_s(clockid_t clock) {
    timespec at{};
    clock_gettime(clock, &at);
    return static_cast<double>(at.tv_sec) + static_cast<double>(at.tv_nsec) * 1.0e-9;
}

/** Whether the App gives the system of this name a row of its own: no row, or an exclusive one, runs it alone. */
bool runs_alone(const char* name) {
    size_t count = 0u;
    const ase::ecs::internal::SystemAccessRow* rows = ase::ecs::internal::system_access_rows(count);
    const auto hash = static_cast<uint32_t>(entt::hashed_string::value(name));
    for (size_t i = 0u; i < count; ++i) {
        if (rows[i].name == hash) {
            return (rows[i].flags & ase::ecs::internal::ACCESS_EXCLUSIVE) != 0u;
        }
    }
    return true;
}

/** The component types of AC-AVT-ECS-0018: one per owner system. */
constexpr uint32_t DET_TYPES = 8u;
constexpr uint32_t DET_ENTITIES = 256u;

template <uint32_t N>
struct DetCell {
    double v = 0.0;
};

/** The counter probe of AC-AVT-ECS-0018: a value in the registry context, written and read in the same pass. */
struct DetCtxCell {
    double v = 0.0;
};

struct DetCtxSeen {
    double v = 0.0;
};

/**
 * Owner N writes its cell from its own value and the cell of its neighbour, both read as the pass start left them:
 * it writes the new state of its type through ecs::next (ARCH 6.1a rule 2, ase/ecs/pass_state.hpp), which lays the
 * second storage of that type by itself, while owner N-1 reads its start state through a plain view in the same level.
 */
template <uint32_t N>
class DetOwnerSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        constexpr uint32_t NEXT = (N + 1u) % DET_TYPES;
        for (auto [entity, own, other] : registry.view<const DetCell<N>, const DetCell<NEXT>>().each()) {
            ase::ecs::next<DetCell<N>>(registry, entity).v = 0.5 * own.v + 0.25 * other.v + 1.0;
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "DetOwnerSystem" + std::to_string(N);
        return text;
    }
};

class DetCtxWriterSystem : public ase::ecs::System {
public:
    const char* name() const override { return "DetCtxWriterSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        if (auto* cell = registry.ctx().find<DetCtxCell>()) {
            cell->v += 1.0;
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

class DetCtxReaderSystem : public ase::ecs::System {
public:
    const char* name() const override { return "DetCtxReaderSystem"; }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        const auto* cell = registry.ctx().find<DetCtxCell>();
        if (cell == nullptr) {
            return;
        }
        for (auto [entity, seen] : registry.view<DetCtxSeen>().each()) {
            (void)entity;
            seen.v = cell->v;
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }
};

template <uint32_t... N>
void lay_det_owners(ase::ecs::App& app, bool reversed, std::integer_sequence<uint32_t, N...>) {
    if (reversed) {
        ((void)app.add_system<DetOwnerSystem<DET_TYPES - 1u - N>>(Schedule::Dynamics), ...);
    } else {
        ((void)app.add_system<DetOwnerSystem<N>>(Schedule::Dynamics), ...);
    }
}

template <uint32_t... N>
void emplace_det_cells(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, uint32_t index,
                       std::integer_sequence<uint32_t, N...>) {
    (registry.emplace<DetCell<N>>(entity, DetCell<N>{static_cast<double>(index) * 0.01 + static_cast<double>(N)}),
     ...);
}

template <uint32_t... N>
void snapshot_det_cells(const ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity,
                        std::vector<double>& out, std::integer_sequence<uint32_t, N...>) {
    (out.push_back(registry.get<DetCell<N>>(entity).v), ...);
}

/** One world of AC-AVT-ECS-0018: the values of every cell after every pass. */
std::vector<std::vector<double>> run_det_world(uint32_t passes, bool reversed, bool one_lane, bool counter) {
    const OneLane lane(one_lane);
    std::vector<std::vector<double>> states;
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    lay_det_owners(app, reversed, std::make_integer_sequence<uint32_t, DET_TYPES>{});
    if (counter) {
        registry.ctx().emplace<DetCtxCell>();
        if (reversed) {
            (void)app.add_system<DetCtxReaderSystem>(Schedule::Dynamics);
            (void)app.add_system<DetCtxWriterSystem>(Schedule::Dynamics);
        } else {
            (void)app.add_system<DetCtxWriterSystem>(Schedule::Dynamics);
            (void)app.add_system<DetCtxReaderSystem>(Schedule::Dynamics);
        }
    }
    std::vector<ase::ecs::Registry::entity_type> entities;
    for (uint32_t i = 0u; i < DET_ENTITIES; ++i) {
        const auto entity = registry.create();
        emplace_det_cells(registry, entity, i, std::make_integer_sequence<uint32_t, DET_TYPES>{});
        if (counter) {
            registry.emplace<DetCtxSeen>(entity);
        }
        entities.push_back(entity);
    }
    app.startup();
    for (uint32_t p = 0u; p < passes; ++p) {
        app.tick(PASS_TICK_S);
        std::vector<double> state;
        for (const auto entity : entities) {
            snapshot_det_cells(registry, entity, state, std::make_integer_sequence<uint32_t, DET_TYPES>{});
            if (counter) {
                state.push_back(registry.get<DetCtxSeen>(entity).v);
            }
        }
        states.push_back(std::move(state));
    }
    app.shutdown();
    return states;
}

/**
 * AC-AVT-ECS-0018: the same start state run three times on a real App: on every lane in the order of the schedule,
 * on one lane (the thread pinned to one core before the App lays its pool), and on every lane with the owners laid
 * in reverse order. state_diff is, after every pass, the count of cell values in which the three states part. The
 * counter probe adds a value in the registry context that one system writes and another reads in the same pass: the
 * order decides what the reader sees.
 */
acc::Trace lane_determinism(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float passes_f = required(params, "passes");
    const bool counter = required(params, "in_place_readers") > 0.5f;
    trace.dt = PASS_TICK_S;
    if (!(passes_f >= 1.0f)) {
        return trace;
    }
    const auto passes = static_cast<uint32_t>(std::lround(passes_f));
    const auto all = run_det_world(passes, false, false, counter);
    const auto one = run_det_world(passes, false, true, counter);
    const auto other = run_det_world(passes, true, false, counter);
    for (uint32_t p = 0u; p < passes; ++p) {
        uint32_t diff = 0u;
        const size_t values = std::min({all[p].size(), one[p].size(), other[p].size()});
        diff += static_cast<uint32_t>(std::max({all[p].size(), one[p].size(), other[p].size()}) - values);
        for (size_t i = 0u; i < values; ++i) {
            diff += (all[p][i] != one[p][i] || all[p][i] != other[p][i]) ? 1u : 0u;
        }
        acc::record(trace, "state_diff", static_cast<float>(diff));
    }
    return trace;
}

/**
 * The most systems a parallel scenario lays, each with a component type of its own (ParCell<N>): the ranges of
 * AC-AVT-ECS-0019, 0020 and 0023 stay at or below it. Every system and every type is a class of its own, and one
 * storage type of the registry costs the compiler a share of the memory of this program: 445 types per scenario ran
 * the syntax check out of 4 GB (2026-12-18). The property each of these criteria judges is the same for every count
 * from two systems up.
 */
constexpr uint32_t PAR_SYSTEMS = 64u;

/** The work of one system of AC-AVT-ECS-0019 per pass, microseconds of wall time on its lane. */
constexpr double LANE_WORK_US = 50.0;

/** The component type system N of a parallel scenario owns: its cell value and the pass that marked it. */
template <uint32_t N>
struct ParCell {
    double v = 0.0;
    uint32_t pass = 0u;
};

/**
 * The log system N of AC-AVT-ECS-0020 owns on the one log entity of its scenario: its load, the counter switch, its
 * marks at the pass start and the changes it saw inside the pass. One type per system, so no two systems write one
 * storage (ARCH 6.1a rule 2) and none reaches shared state through registry.ctx() (rule 12, F2079 physics 2026-12-18).
 */
template <uint32_t N>
struct JrnLog {
    uint32_t changes = 0u;
    uint32_t direct = 0u;
    uint32_t start_count = 0u;
    uint32_t seen_changed = 0u;
};

/** The mark of the counter probe of AC-AVT-ECS-0023: system 0 leaves the storage of its cells to its first change. */
struct StoreLateTag {};

/** A system of AC-AVT-ECS-0019: it owns its cells and works LANE_WORK_US per pass. */
template <uint32_t N>
class LaneWorkSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        for (auto [entity, cell] : registry.view<ParCell<N>>().each()) {
            (void)entity;
            cell.v = cell.v * 0.5 + 1.0;
        }
        spin_us(LANE_WORK_US);
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "LaneWorkSystem" + std::to_string(N);
        return text;
    }
};

template <uint32_t... N>
void lay_lane_systems(ase::ecs::App& app, uint32_t count, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)app.add_system<LaneWorkSystem<N>>(Schedule::Dynamics) : (void)0), ...);
}

template <uint32_t... N>
void emplace_lane_cells(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, uint32_t count,
                        std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)registry.emplace<ParCell<N>>(entity) : (void)0), ...);
}

/** Keeps the lines that carry `part` while it lives, through a callback sink in the logger slot of ase-log: without
 *  a sink no line of the App reaches the run log of this program (the budget run of 2026-12-22 01:41 named none). */
class KeptLineProbe {
public:
    explicit KeptLineProbe(const std::string& part) : kept_(ase::log::internal::logger_slot()) {
        auto sink = std::make_shared<spdlog::sinks::callback_sink_mt>([this, part](const spdlog::details::log_msg& msg) {
            std::string line(msg.payload.data(), msg.payload.size());
            if (line.find(part) != std::string::npos) {
                lines_.push_back(std::move(line));
            }
        });
        auto logger = std::make_shared<spdlog::logger>("ecs-kept-line-probe", sink);
        logger->set_level(spdlog::level::trace);
        ase::log::internal::logger_slot() = logger;
    }
    ~KeptLineProbe() { ase::log::internal::logger_slot() = kept_; }
    KeptLineProbe(const KeptLineProbe&) = delete;
    KeptLineProbe& operator=(const KeptLineProbe&) = delete;
    const std::vector<std::string>& lines() const { return lines_; }
private:
    std::shared_ptr<spdlog::logger> kept_;
    std::vector<std::string> lines_;
};

/**
 * AC-AVT-ECS-0019: n_systems systems on a real App, each owning its cells on n_entities entities and working
 * LANE_WORK_US per pass. lane_share is, per tick of PASS_TICK_S filled with passes, the CPU seconds of the process
 * divided by the wall seconds of the tick and the lanes its passes can fill: equal systems run in whole rounds over
 * the allowed cores, so that is the systems divided by the rounds (64 on 4 cores fill 4, 5 on 4 cores fill 2.5, one
 * system fills 1, T0838). A single pass lasts 0.07 to 1 ms, and one interruption of the machine of that length decided
 * it alone (T0860: 28 of 30 passes at 0.66 to 0.95, two at 0.53); a player meets the tick, never the single pass. The
 * counter probe runs the same world pinned to one core and divides by the same lanes.
 */
acc::Trace lane_share(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const float entities_f = required(params, "n_entities");
    const float passes_f = required(params, "passes");
    const bool forced = required(params, "lanes_forced") > 0.5f;
    trace.dt = PASS_TICK_S;
    if (!(systems_f >= 1.0f) || !(entities_f >= 1.0f) || !(passes_f >= 1.0f)) {
        return trace;
    }
    const auto systems = std::min(static_cast<uint32_t>(std::lround(systems_f)), PAR_SYSTEMS);
    const uint32_t cores_allowed = affinity_cores();
    const uint32_t rounds = (systems + cores_allowed - 1u) / cores_allowed;
    const double lanes = static_cast<double>(systems) / static_cast<double>(rounds);
    const OneLane lane(forced);
    // what the App says about its parallel pass ("[App] parallel level ..." beside a parallel_level_born or
    // parallel_level_storages warning, "[App] parallel balance ..." at shutdown) stands beside the least sample
    KeptLineProbe said("parallel");
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    lay_lane_systems(app, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    for (uint32_t i = 0u; i < static_cast<uint32_t>(std::lround(entities_f)); ++i) {
        emplace_lane_cells(registry, registry.create(), systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    }
    app.startup();
    const auto passes = static_cast<uint32_t>(std::lround(passes_f));
    float least = 0.0f;
    uint32_t least_pass = 0u;
    double least_cpu = 0.0;
    double least_wall = 0.0;
    std::string spoken;  // per pass that drew a line of the App: " pass P: N line(s)"
    // the cores the run may use and the sample of every pass: the lane systems wait by wall time (spin_us), so the
    // balance of the App looks the same on one core as on four, and only the samples say which passes ran narrow
    std::string cores;
    cpu_set_t mask;
    CPU_ZERO(&mask);
    if (sched_getaffinity(0, sizeof(mask), &mask) == 0) {
        for (int core = 0; core < CPU_SETSIZE; ++core) {
            if (CPU_ISSET(core, &mask)) {
                cores += (cores.empty() ? "" : ",") + std::to_string(core);
            }
        }
    }
    // beside each sample the milliseconds other tasks held the cores of the tick and the host stole from one of them
    // (acceptance_core_time.hpp, T0866): a reading, the share is judged on the full wall time
    std::string samples;
    for (uint32_t p = 0u; p < passes; ++p) {
        const size_t lines_before = said.lines().size();
        const acc::StolenSample stolen_before = acc::stolen_sample();
        const acc::CoreUse use_before = acc::core_use();
        const double cpu0 = clock_s(CLOCK_PROCESS_CPUTIME_ID);
        const double wall0 = clock_s(CLOCK_MONOTONIC);
        double wall = 0.0;
        do {
            app.tick(PASS_TICK_S);
            wall = clock_s(CLOCK_MONOTONIC) - wall0;
        } while (wall < static_cast<double>(PASS_TICK_S));
        const double cpu = clock_s(CLOCK_PROCESS_CPUTIME_ID) - cpu0;
        const float share = static_cast<float>(cpu / (wall * lanes));
        acc::record(trace, "lane_share", share);
        const double foreign_s = acc::foreign_between(use_before, acc::core_use());
        const double stolen_s = acc::stolen_between(stolen_before, acc::stolen_sample());
        samples += " " + std::to_string(share).substr(0u, 5u) + " (" + std::to_string(foreign_s * 1000.0).substr(0u, 4u) +
                   "/" + std::to_string(std::lround(stolen_s * 1000.0)) + ")";
        if (p == 0u || share < least) {
            least = share;
            least_pass = p;
            least_cpu = cpu;
            least_wall = wall;
        }
        if (said.lines().size() > lines_before) {
            spoken += " tick " + std::to_string(p) + ": " + std::to_string(said.lines().size() - lines_before) +
                      " line(s);";
        }
        if (acc::stopped(trace)) {
            break;
        }
    }
    app.shutdown();
    std::string lines_said;
    for (const std::string& line : said.lines()) {
        lines_said += "\n    " + line;
    }
    MESSAGE("lane_share: least sample " << least << " at tick " << least_pass << " of " << passes << " (cpu "
            << least_cpu << " s, wall " << least_wall << " s, width " << lanes << ", one lane forced "
            << std::string(forced ? "yes" : "no") << ", cores of the mask at the start " << cores
            << "); samples of the ticks in their order (ms foreign/ms stolen of the hardest hit core):" << samples
            << "; ticks with a line of the App about its parallel pass:"
            << (spoken.empty() ? std::string(" none;") : spoken) << " the " << said.lines().size()
            << " line(s) of the run, shutdown included:" << lines_said);
    return trace;
}

/**
 * A system of AC-AVT-ECS-0020: every pass it destroys the entities it made in the pass before and makes n_changes new
 * ones with its mark, through the journal (the counter probe is JrnDirectSystem). Before and after its own
 * changes it counts its marks: any count other than the pass start is a change seen inside the pass.
 */
template <uint32_t N>
class JrnChangeSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override {
        (void)registry.storage<ParCell<N>>();
        (void)registry.storage<JrnLog<N>>();
    }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto marks = registry.view<ParCell<N>>();
        for (auto [log_entity, log] : registry.view<JrnLog<N>>().each()) {
            (void)log_entity;
            const auto before = static_cast<uint32_t>(marks.size());
            ase::ecs::Journal journal = ase::ecs::journal(registry);
            journal.destroy(marks.begin(), marks.end());
            for (uint32_t i = 0u; i < log.changes; ++i) {
                const auto entity = journal.create();
                journal.emplace<ParCell<N>>(entity, ParCell<N>{});
            }
            const auto after = static_cast<uint32_t>(registry.view<ParCell<N>>().size());
            log.seen_changed = (before != log.start_count ? 1u : 0u) + (after != log.start_count ? 1u : 0u);
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

    static const std::string& label() {
        static const std::string text = "JrnChangeSystem" + std::to_string(N);
        return text;
    }
};

/**
 * The counter probe of AC-AVT-ECS-0020 in a class of its own: the same changes, written directly on the registry.
 * Its own class, so the nominal JrnChangeSystem holds no direct registry call the access table must keep alone
 * (physics 2026-12-18: one body with both branches ran the nominal case alone too).
 */
template <uint32_t N>
class JrnDirectSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override {
        (void)registry.storage<ParCell<N>>();
        (void)registry.storage<JrnLog<N>>();
    }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto marks = registry.view<ParCell<N>>();
        for (auto [log_entity, log] : registry.view<JrnLog<N>>().each()) {
            (void)log_entity;
            if (log.direct == 0u) {
                continue;
            }
            const auto before = static_cast<uint32_t>(marks.size());
            const std::vector<ase::ecs::Registry::entity_type> old(marks.begin(), marks.end());
            registry.destroy(old.begin(), old.end());
            for (uint32_t i = 0u; i < log.changes; ++i) {
                registry.emplace<ParCell<N>>(registry.create());
            }
            const auto after = static_cast<uint32_t>(registry.view<ParCell<N>>().size());
            log.seen_changed = (before != log.start_count ? 1u : 0u) + (after != log.start_count ? 1u : 0u);
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

    static const std::string& label() {
        static const std::string text = "JrnDirectSystem" + std::to_string(N);
        return text;
    }
};

template <uint32_t... N>
void lay_jrn_systems(ase::ecs::App& app, uint32_t count, bool direct, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (direct ? (void)app.add_system<JrnDirectSystem<N>>(Schedule::Dynamics)
                          : (void)app.add_system<JrnChangeSystem<N>>(Schedule::Dynamics))
                : (void)0), ...);
}

template <uint32_t... N>
void count_jrn_marks(ase::ecs::Registry& registry, std::vector<uint32_t>& out, uint32_t count,
                     std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)(out[N] = static_cast<uint32_t>(registry.storage<ParCell<N>>().size())) : (void)0), ...);
}

/** Lays the log of every system on `entity` with the load and the switch of the scenario. */
template <uint32_t... N>
void lay_jrn_logs(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, uint32_t count,
                  uint32_t changes, uint32_t direct, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)registry.emplace<JrnLog<N>>(entity, JrnLog<N>{changes, direct, 0u, 0u}) : (void)0), ...);
}

/** Before a pass: writes each system's marks into its log and clears what it saw. */
template <uint32_t... N>
void open_jrn_pass(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, uint32_t count,
                   std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)(registry.get<JrnLog<N>>(entity).start_count =
                             static_cast<uint32_t>(registry.storage<ParCell<N>>().size()),
                         registry.get<JrnLog<N>>(entity).seen_changed = 0u)
                : (void)0), ...);
}

/** After a pass: the changes the systems saw inside it, summed over their logs. */
template <uint32_t... N>
uint32_t seen_in_jrn_pass(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, uint32_t count,
                          std::integer_sequence<uint32_t, N...>) {
    return ((N < count ? registry.get<JrnLog<N>>(entity).seen_changed : 0u) + ... + 0u);
}

template <uint32_t... N>
uint32_t count_alone_jrn(uint32_t count, bool direct, std::integer_sequence<uint32_t, N...>) {
    return ((N < count && runs_alone(direct ? JrnDirectSystem<N>::label().c_str() : JrnChangeSystem<N>::label().c_str())
                 ? 1u
                 : 0u) + ... + 0u);
}

/**
 * AC-AVT-ECS-0020: n_systems systems on a real App that change the structure every pass. journal_off is, after every
 * pass, the changes a system saw inside the pass, plus the deviation of every system's marks from n_changes, plus the
 * systems the App runs alone (no access row of their own, or an exclusive one).
 */
acc::Trace structural_journal(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const float changes_f = required(params, "n_changes");
    const float passes_f = required(params, "passes");
    const bool direct = required(params, "direct_changes") > 0.5f;
    trace.dt = PASS_TICK_S;
    if (!(systems_f >= 1.0f) || !(changes_f >= 1.0f) || !(passes_f >= 1.0f)) {
        return trace;
    }
    const auto systems = std::min(static_cast<uint32_t>(std::lround(systems_f)), PAR_SYSTEMS);
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    const auto changes = static_cast<uint32_t>(std::lround(changes_f));
    const auto log = registry.create();
    lay_jrn_logs(registry, log, systems, changes, direct ? 1u : 0u, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    lay_jrn_systems(app, systems, direct, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    const uint32_t alone = count_alone_jrn(systems, direct, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    app.startup();
    std::vector<uint32_t> counts(systems, 0u);
    // A CREATE WITHOUT SPACE IS REFUSED (ARCH_ASE_HUB section 2a; B4435, drawn 2026-12-21 16:34 at 60 systems of 8880
    // births): the entities of the pass before live until the level end, so a pass asks for places beside them, and
    // two generations of that draw are 1065600 entities against the 1048575 the entity mask numbers. The entities the
    // space cannot hold are missing by the rule, no fewer and at most one more per system, since each gets its share
    // of the room rounded down. Where the space holds them all, one missing entity is off as before.
    constexpr auto ENTITY_CEILING = static_cast<uint64_t>(
        entt::entt_traits<ase::ecs::Registry::entity_type>::entity_mask);
    for (uint32_t p = 0u; p < static_cast<uint32_t>(std::lround(passes_f)); ++p) {
        open_jrn_pass(registry, log, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
        const uint64_t asked = static_cast<uint64_t>(registry.storage<ase::ecs::Registry::entity_type>().free_list()) +
                               static_cast<uint64_t>(systems) * changes;
        const uint64_t refused = asked > ENTITY_CEILING ? asked - ENTITY_CEILING : 0u;
        app.tick(PASS_TICK_S);
        count_jrn_marks(registry, counts, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
        uint32_t off = alone + seen_in_jrn_pass(registry, log, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
        uint64_t missing = 0u;
        for (uint32_t k = 0u; k < systems; ++k) {
            off += counts[k] > changes ? counts[k] - changes : 0u;
            missing += counts[k] < changes ? changes - counts[k] : 0u;
        }
        const uint64_t most_missing = refused > 0u ? refused + systems : 0u;
        off += static_cast<uint32_t>(missing > most_missing ? missing - most_missing
                                                            : (missing < refused ? refused - missing : 0u));
        acc::record(trace, "journal_off", static_cast<float>(off));
    }
    app.shutdown();
    return trace;
}

/**
 * A system of AC-AVT-ECS-0025: every pass it replaces its entities through the journal and works LANE_WORK_US. The work
 * is what sends its level to the lanes: App keeps a level on its own thread while its members cost less than handing
 * it out (app.cpp, `pays`), and births that short alone would leave the lanes unused in every burst.
 */
template <uint32_t N>
class JrnBirthSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override {
        (void)registry.storage<ParCell<N>>();
        (void)registry.storage<JrnLog<N>>();
    }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto marks = registry.view<ParCell<N>>();
        for (auto [log_entity, log] : registry.view<JrnLog<N>>().each()) {
            (void)log_entity;
            ase::ecs::Journal journal = ase::ecs::journal(registry);
            journal.destroy(marks.begin(), marks.end());
            for (uint32_t i = 0u; i < log.changes; ++i) {
                const auto entity = journal.create();
                journal.emplace<ParCell<N>>(entity, ParCell<N>{});
            }
        }
        spin_us(LANE_WORK_US);
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "JrnBirthSystem" + std::to_string(N);
        return text;
    }
};

template <uint32_t... N>
void lay_birth_systems(ase::ecs::App& app, uint32_t count, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)app.add_system<JrnBirthSystem<N>>(Schedule::Dynamics) : (void)0), ...);
}

/** Sets the births every system makes in the next pass: one each, `burst` for the system at place `bursting`. */
template <uint32_t... N>
void load_jrn_pass(ase::ecs::Registry& registry, ase::ecs::Registry::entity_type entity, uint32_t count,
                   uint32_t bursting, uint32_t burst, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)(registry.get<JrnLog<N>>(entity).changes = N == bursting ? burst : 1u) : (void)0), ...);
}

/** Adds the live entities with the mark of system N to `out`, their numbers in rising order. */
template <uint32_t N>
void add_jrn_births(ase::ecs::Registry& registry, std::vector<std::vector<uint32_t>>& out) {
    std::vector<uint32_t> numbers;
    for (const auto entity : registry.view<ParCell<N>>()) {
        if (registry.valid(entity)) {
            numbers.push_back(static_cast<uint32_t>(entity));
        }
    }
    std::sort(numbers.begin(), numbers.end());
    out.push_back(std::move(numbers));
}

template <uint32_t... N>
std::vector<std::vector<uint32_t>> jrn_births(ase::ecs::Registry& registry, uint32_t count,
                                              std::integer_sequence<uint32_t, N...>) {
    std::vector<std::vector<uint32_t>> births;
    ((N < count ? add_jrn_births<N>(registry, births) : (void)0), ...);
    return births;
}

/** One world of AC-AVT-ECS-0025, per pass: the numbers every system bore, and the lines that set systems alone. */
struct BirthWorld {
    std::vector<std::vector<std::vector<uint32_t>>> births;
    std::vector<uint32_t> alone_lines;
};

BirthWorld run_birth_world(uint32_t systems, uint32_t quiet, uint32_t bursts, uint32_t made, bool one_lane) {
    const OneLane lane(one_lane);
    BirthWorld world;
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    const auto log = registry.create();
    lay_jrn_logs(registry, log, systems, 1u, 0u, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    lay_birth_systems(app, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    app.startup();
    const NetLineProbe alone("tick alone from now on");
    for (uint32_t p = 0u; p < quiet + bursts; ++p) {
        const uint32_t bursting = p < quiet ? systems : (p - quiet) % systems;
        load_jrn_pass(registry, log, systems, bursting, made, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
        app.tick(PASS_TICK_S);
        world.births.push_back(jrn_births(registry, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{}));
        world.alone_lines.push_back(alone.lines());
    }
    app.shutdown();
    return world;
}

/**
 * AC-AVT-ECS-0025: n_systems systems on a real App replace their entities through the journal in every pass, one birth
 * each. After quiet passes the burst starts: in every one of the bursts passes another system bears burst_births, far
 * more than the room the plan kept for it. births_off is, after every pass, the births missing or too many, plus the
 * numbers borne twice, plus the lines by which the App set systems to tick alone, plus the numbers in which the world
 * on every lane and the world on one lane part. The burst moves on, so a storage that grows with every burst while its
 * free places stand unused reaches the entity mask and refuses births although the room is there. The counter probe
 * lets the bursting system bear lost_births fewer than asked.
 */
acc::Trace journal_burst(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const float burst_f = required(params, "burst_births");
    const float quiet_f = required(params, "quiet");
    const float bursts_f = required(params, "bursts");
    const float lost_f = required(params, "lost_births");
    trace.dt = PASS_TICK_S;
    if (!(systems_f >= 1.0f) || !(burst_f >= 1.0f) || !(quiet_f >= 0.0f) || !(bursts_f >= 1.0f) || !(lost_f >= 0.0f)) {
        return trace;
    }
    const auto systems = std::min(static_cast<uint32_t>(std::lround(systems_f)), PAR_SYSTEMS);
    const auto burst = static_cast<uint32_t>(std::lround(burst_f));
    const auto quiet = static_cast<uint32_t>(std::lround(quiet_f));
    const auto bursts = static_cast<uint32_t>(std::lround(bursts_f));
    const uint32_t made = burst - std::min(static_cast<uint32_t>(std::lround(lost_f)), burst);
    const BirthWorld all = run_birth_world(systems, quiet, bursts, made, false);
    const BirthWorld one = run_birth_world(systems, quiet, bursts, made, true);
    for (uint32_t p = 0u; p < quiet + bursts; ++p) {
        uint32_t off = all.alone_lines[p] + one.alone_lines[p];
        std::vector<uint32_t> numbers;
        for (uint32_t k = 0u; k < systems; ++k) {
            const uint32_t asked = p >= quiet && k == (p - quiet) % systems ? burst : 1u;
            const std::vector<uint32_t>& born = all.births[p][k];
            const std::vector<uint32_t>& single = one.births[p][k];
            const auto stands = static_cast<uint32_t>(born.size());
            off += stands > asked ? stands - asked : asked - stands;
            numbers.insert(numbers.end(), born.begin(), born.end());
            std::vector<uint32_t> parted;
            std::set_symmetric_difference(born.begin(), born.end(), single.begin(), single.end(),
                                          std::back_inserter(parted));
            off += static_cast<uint32_t>(parted.size());
        }
        std::sort(numbers.begin(), numbers.end());
        off += static_cast<uint32_t>(numbers.end() - std::unique(numbers.begin(), numbers.end()));
        acc::record(trace, "births_off", static_cast<float>(off));
    }
    return trace;
}

/**
 * A system of AC-AVT-ECS-0026: every pass it replaces its entities through the journal, creating and laying its cells
 * through the single calls of ecs::journal (BULK false) or through ecs::journal_bulk (BULK true), and works LANE_WORK_US
 * so its level goes to the lanes. The destroy stays on ecs::journal in both, on the same lane journal. With the
 * counter switch of its log (direct) system 0 of the bulk world leaves out the cell of its last birth.
 */
template <uint32_t N, bool BULK>
class JrnBulkSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override {
        (void)registry.storage<ParCell<N>>();
        (void)registry.storage<JrnLog<N>>();
    }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        auto marks = registry.view<ParCell<N>>();
        for (auto [log_entity, log] : registry.view<JrnLog<N>>().each()) {
            (void)log_entity;
            ase::ecs::Journal journal = ase::ecs::journal(registry);
            journal.destroy(marks.begin(), marks.end());
            if constexpr (BULK) {
                ase::ecs::JournalBulk bulk = ase::ecs::journal_bulk(registry);
                for (uint32_t i = 0u; i < log.changes; ++i) {
                    const auto entity = bulk.create();
                    if (N == 0u && log.direct > 0u && i + 1u == log.changes) {
                        continue;
                    }
                    bulk.emplace<ParCell<N>>(entity, ParCell<N>{static_cast<double>(i), log.changes});
                }
            } else {
                for (uint32_t i = 0u; i < log.changes; ++i) {
                    const auto entity = journal.create();
                    journal.emplace<ParCell<N>>(entity, ParCell<N>{static_cast<double>(i), log.changes});
                }
            }
        }
        spin_us(LANE_WORK_US);
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = std::string(BULK ? "JrnBulkSystem" : "JrnSingleSystem") + std::to_string(N);
        return text;
    }
};

template <bool BULK, uint32_t... N>
void lay_bulk_systems(ase::ecs::App& app, uint32_t count, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)app.add_system<JrnBulkSystem<N, BULK>>(Schedule::Dynamics) : (void)0), ...);
}

/** The cells of system N after a pass: entity number and value, in rising order of the number. */
using BulkCells = std::vector<std::pair<uint32_t, double>>;

template <uint32_t N>
void add_bulk_cells(ase::ecs::Registry& registry, std::vector<BulkCells>& out) {
    BulkCells cells;
    for (auto [entity, cell] : registry.view<ParCell<N>>().each()) {
        cells.emplace_back(static_cast<uint32_t>(entity), cell.v);
    }
    std::sort(cells.begin(), cells.end());
    out.push_back(std::move(cells));
}

template <uint32_t... N>
std::vector<BulkCells> bulk_cells(ase::ecs::Registry& registry, uint32_t count, std::integer_sequence<uint32_t, N...>) {
    std::vector<BulkCells> cells;
    ((N < count ? add_bulk_cells<N>(registry, cells) : (void)0), ...);
    return cells;
}

/** One world of AC-AVT-ECS-0026, per pass: the cells of every system, and the lines that set systems alone. */
struct BulkWorld {
    std::vector<std::vector<BulkCells>> cells;
    std::vector<uint32_t> alone_lines;
};

template <bool BULK>
BulkWorld run_bulk_world(uint32_t systems, uint32_t changes, uint32_t passes, uint32_t dropped) {
    BulkWorld world;
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    const auto log = registry.create();
    lay_jrn_logs(registry, log, systems, changes, BULK ? dropped : 0u, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    lay_bulk_systems<BULK>(app, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    app.startup();
    const NetLineProbe alone("tick alone from now on");
    for (uint32_t p = 0u; p < passes; ++p) {
        app.tick(PASS_TICK_S);
        world.cells.push_back(bulk_cells(registry, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{}));
        world.alone_lines.push_back(alone.lines());
    }
    app.shutdown();
    return world;
}

/**
 * AC-AVT-ECS-0026: n_systems systems on a real App replace n_changes entities each per pass through the journal, on all
 * lanes, once with the single calls and once with JournalBulk (register P1226). bulk_off is, after every pass, the
 * cells of a system in the single world that stand more or fewer than asked, plus the cells (entity number and value)
 * in which the two worlds part, plus the lines by which the App set systems to tick alone in either world. The batch
 * resolves the lane once per tick and is otherwise the same call, so the two worlds must hold the same entities with
 * the same values, bit for bit. The counter probe lets system 0 of the bulk world leave out its last cell.
 */
acc::Trace journal_bulk_equal(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const float changes_f = required(params, "n_changes");
    const float passes_f = required(params, "passes");
    const float dropped_f = required(params, "dropped_cells");
    trace.dt = PASS_TICK_S;
    if (!(systems_f >= 1.0f) || !(changes_f >= 1.0f) || !(passes_f >= 1.0f) || !(dropped_f >= 0.0f)) {
        return trace;
    }
    const auto systems = std::min(static_cast<uint32_t>(std::lround(systems_f)), PAR_SYSTEMS);
    const auto changes = static_cast<uint32_t>(std::lround(changes_f));
    const auto passes = static_cast<uint32_t>(std::lround(passes_f));
    const auto dropped = static_cast<uint32_t>(std::lround(dropped_f));
    const BulkWorld single = run_bulk_world<false>(systems, changes, passes, 0u);
    const BulkWorld bulk = run_bulk_world<true>(systems, changes, passes, dropped);
    for (uint32_t p = 0u; p < passes; ++p) {
        uint32_t off = single.alone_lines[p] + bulk.alone_lines[p];
        for (uint32_t k = 0u; k < systems; ++k) {
            const BulkCells& one = single.cells[p][k];
            const BulkCells& many = bulk.cells[p][k];
            const auto stands = static_cast<uint32_t>(one.size());
            off += stands > changes ? stands - changes : changes - stands;
            BulkCells parted;
            std::set_symmetric_difference(one.begin(), one.end(), many.begin(), many.end(), std::back_inserter(parted));
            off += static_cast<uint32_t>(parted.size());
        }
        acc::record(trace, "bulk_off", static_cast<float>(off));
    }
    return trace;
}

/** The reasons of the generated access table that name a coupling the model forbids (ARCH 6.1a rules 12, 13). */
constexpr const char* HIDDEN_REASONS[] = {"takes a lock or an atomic", "hands the registry to", "hands a computed id to",
                                          "whose access is not classified"};

/** The systems of an access table text whose reasons to run alone name a hidden coupling. */
uint32_t hidden_alone_of(const std::string& text) {
    uint32_t count = 0u;
    size_t at = 0u;
    while ((at = text.find("\"why\": [", at)) != std::string::npos) {
        const size_t end = text.find(']', at);
        if (end == std::string::npos) {
            break;
        }
        const std::string block = text.substr(at, end - at);
        for (const char* reason : HIDDEN_REASONS) {
            if (block.find(reason) != std::string::npos) {
                ++count;
                break;
            }
        }
        at = end;
    }
    return count;
}

/**
 * AC-AVT-ECS-0022: the generated access table of the tree (core/ase-ecs/data/system_access.json, the source of the
 * rows the App plans with). hidden_alone is the count of systems the table runs alone for a lock or an atomic, a
 * registry handed to a function of another file, a computed id handed to a storage laying function, or a registry
 * call it cannot classify. The counter probe plants a manager with game state behind a lock, called by every one of
 * n_systems systems: the signal must count each of them.
 */
acc::Trace hidden_coupling(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const bool locks = required(params, "ctx_locks") > 0.5f;
    trace.dt = 1.0f;
    if (!(systems_f >= 1.0f)) {
        return trace;
    }
    std::ifstream file(std::string(ASE_ECS_ACCEPTANCE_DIR) + "/../data/system_access.json");
    if (!file) {
        return trace;  // no table, no sample: a scenario that judges nothing is red
    }
    std::stringstream text;
    text << file.rdbuf();
    std::string table = text.str();
    if (locks) {
        for (uint32_t k = 0u; k < static_cast<uint32_t>(std::lround(systems_f)); ++k) {
            table += "\n\"why\": [\"takes a lock or an atomic, shared state no storage shows\"],";
        }
    }
    acc::record(trace, "hidden_alone", static_cast<float>(hidden_alone_of(table)));
    return trace;
}

/**
 * A system of AC-AVT-ECS-0023: every pass it marks a new entity of its own through the journal and destroys the one
 * of the pass before. It lays the storage of its mark in on_start; the counter probe leaves system 0 without it, so
 * its storage is laid at its first change, inside a pass.
 */
template <uint32_t N>
class StoreMarkSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override {
        if (N != 0u || registry.storage<StoreLateTag>().empty()) {
            (void)registry.storage<ParCell<N>>();
        }
    }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        ase::ecs::Journal journal = ase::ecs::journal(registry);
        if (const auto* marks = std::as_const(registry).storage<ParCell<N>>()) {
            const entt::sparse_set& entities = *marks;  // the entities of the storage, not its components
            journal.destroy(entities.begin(), entities.end());
        }
        const auto entity = journal.create();
        journal.emplace<ParCell<N>>(entity, ParCell<N>{});
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "StoreMarkSystem" + std::to_string(N);
        return text;
    }
};

template <uint32_t... N>
void lay_store_systems(ase::ecs::App& app, uint32_t count, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)app.add_system<StoreMarkSystem<N>>(Schedule::Dynamics) : (void)0), ...);
}

/** The component storages the registry holds. */
size_t storages_of(ase::ecs::Registry& registry) {
    size_t count = 0u;
    for (auto&& entry : registry.storage()) {
        (void)entry;
        ++count;
    }
    return count;
}

/**
 * AC-AVT-ECS-0023: n_systems systems on a real App whose storages are laid before the first pass. storages_in_level
 * is, per pass, the count of component storages the registry holds after the pass and did not hold before it. The
 * counter probe (laid_in_level) leaves the storage of system 0 to its first change.
 */
acc::Trace storage_before_pass(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const float passes_f = required(params, "passes");
    const bool late = required(params, "laid_in_level") > 0.5f;
    trace.dt = PASS_TICK_S;
    if (!(systems_f >= 1.0f) || !(passes_f >= 1.0f)) {
        return trace;
    }
    const auto systems = std::min(static_cast<uint32_t>(std::lround(systems_f)), PAR_SYSTEMS);
    ase::ecs::App app;
    ase::ecs::Registry& registry = app.registry();
    if (late) {
        registry.emplace<StoreLateTag>(registry.create());  // StoreMarkSystem<0>::on_start leaves its storage
    }
    lay_store_systems(app, systems, std::make_integer_sequence<uint32_t, PAR_SYSTEMS>{});
    app.startup();
    for (uint32_t p = 0u; p < static_cast<uint32_t>(std::lround(passes_f)); ++p) {
        const size_t before = storages_of(registry);
        app.tick(PASS_TICK_S);
        const size_t after = storages_of(registry);
        acc::record(trace, "storages_in_level", after > before ? static_cast<float>(after - before) : 0.0f);
    }
    app.shutdown();
    return trace;
}

/** The unit of AC-AVT-ECS-0028, its systems at most, and what each of them did: its runs, counted by itself. */
constexpr uint32_t STEADY_SYSTEMS = 8u;
constexpr const char* STEADY_UNIT = "steady-unit";
struct SteadyTape {
    float cost_us = 0.0f;
    uint32_t runs[STEADY_SYSTEMS] = {};
};

/** A system of AC-AVT-ECS-0028: it works cost_us in every pass and counts its runs in a place of its own. */
template <uint32_t N>
class SteadyWorkSystem : public ase::ecs::System {
public:
    const char* name() const override { return label().c_str(); }
    void on_start(ase::ecs::Registry& registry) override { (void)registry; }
    void tick(ase::ecs::Registry& registry, float dt) override {
        (void)dt;
        if (auto* tape = registry.ctx().find<SteadyTape>(); tape != nullptr) {
            ++tape->runs[N];
            spin_us(static_cast<double>(tape->cost_us));
        }
    }
    void on_stop(ase::ecs::Registry& registry) override { (void)registry; }

private:
    static const std::string& label() {
        static const std::string text = "SteadyWorkSystem" + std::to_string(N);
        return text;
    }
};

template <uint32_t... N>
void lay_steady_systems(ase::ecs::App& app, uint32_t count, std::integer_sequence<uint32_t, N...>) {
    ((N < count ? (void)app.add_system<SteadyWorkSystem<N>>(Schedule::Dynamics) : (void)0), ...);
}

/**
 * How many statements of the steady line of a unit are wrong, `systems` when no line stands: a system of the unit it
 * does not name, a name the unit does not hold, a mean below the work the system did, a worst run below its mean, a
 * system behind a cheaper one, runs other than the systems counted, and means that do not sum to the mean of the unit.
 * The line: "unit steady <unit>@<schedule>: <n> runs, <us> us mean; <System>=<mean us>/<worst us> ...".
 */
uint32_t steady_faults(const std::vector<std::string>& lines, uint32_t systems, uint32_t runs, float cost_us) {
    const std::string mark = std::string("unit steady ") + STEADY_UNIT + "@";
    std::string line;
    for (const std::string& written : lines) {
        if (const size_t at = written.find(mark); at != std::string::npos) {
            line = written.substr(at + mark.size());  // the last line of the unit counts
        }
    }
    const size_t head = line.find(": ");
    const size_t list = line.find(';');
    unsigned int told_runs = 0u;
    unsigned int unit_mean = 0u;
    if (head == std::string::npos || list == std::string::npos ||
        std::sscanf(line.c_str() + head + 2u, "%u runs, %u us mean", &told_runs, &unit_mean) != 2) {
        return systems;
    }
    std::vector<std::string> missing;
    for (uint32_t k = 0u; k < systems; ++k) {
        missing.push_back("SteadyWorkSystem" + std::to_string(k));
    }
    uint32_t faults = told_runs == runs ? 0u : 1u;
    uint64_t sum = 0u;
    unsigned int before = UINT32_MAX;
    std::istringstream entries(line.substr(list + 1u));
    for (std::string entry; entries >> entry;) {
        const size_t sign = entry.find('=');
        unsigned int mean = 0u;
        unsigned int worst = 0u;
        const auto known = std::find(missing.begin(), missing.end(), entry.substr(0u, sign));
        if (sign == std::string::npos || known == missing.end() ||
            std::sscanf(entry.c_str() + sign + 1u, "%u/%u", &mean, &worst) != 2) {
            ++faults;
            continue;
        }
        missing.erase(known);
        // a mean in whole us may stand up to one below the time it was rounded from
        if (static_cast<float>(mean) + 1.0f < cost_us || worst < mean || mean > before) {
            ++faults;
        }
        before = mean;
        sum += mean;
    }
    // every mean, that of the unit as well, is rounded to a whole us once
    const uint64_t apart = sum > unit_mean ? sum - unit_mean : unit_mean - sum;
    if (apart > static_cast<uint64_t>(systems) + 1u) {
        ++faults;
    }
    return faults + static_cast<uint32_t>(missing.size());
}

/**
 * AC-AVT-ECS-0028: a real App with one unit of n_systems systems that each work cost_us in every one of `passes`
 * passes, then ended. unnamed_systems is the count of wrong statements of the steady line of that unit
 * (steady_faults). The counter probe (unlaid_system) leaves the last system out of the App: the line cannot name it,
 * and the count has to see that.
 */
acc::Trace unit_system_cost(const std::vector<acc::Param>& params) {
    acc::Trace trace;
    const float systems_f = required(params, "n_systems");
    const float passes_f = required(params, "passes");
    const float cost_us = required(params, "cost_us");
    const bool unlaid = required(params, "unlaid_system") > 0.5f;
    trace.dt = 1.0f;
    if (!(systems_f >= 1.0f) || !(passes_f >= 1.0f) || !(cost_us > 0.0f)) {
        return trace;
    }
    const auto systems = std::min(static_cast<uint32_t>(std::lround(systems_f)), STEADY_SYSTEMS);
    const KeptLineProbe probe("unit steady ");
    ase::ecs::App app;
    SteadyTape& tape = app.registry().ctx().emplace<SteadyTape>();
    tape.cost_us = cost_us;
    app.set_source(STEADY_UNIT);
    lay_steady_systems(app, unlaid ? systems - 1u : systems, std::make_integer_sequence<uint32_t, STEADY_SYSTEMS>{});
    app.startup();
    for (uint32_t p = 0u; p < static_cast<uint32_t>(std::lround(passes_f)); ++p) {
        app.tick(PASS_TICK_S);
    }
    const uint32_t runs = tape.runs[0];
    app.shutdown();
    acc::record(trace, "unnamed_systems", static_cast<float>(steady_faults(probe.lines(), systems, runs, cost_us)));
    return trace;
}

acc::Scenario scenario_named(const std::string& name) {
    if (name == "unit_system_cost") return unit_system_cost;
    if (name == "schedule_one_level") return schedule_one_level;
    if (name == "converted_unit_one_level") return converted_unit_one_level;
    if (name == "lane_determinism") return lane_determinism;
    if (name == "lane_share") return lane_share;
    if (name == "structural_journal") return structural_journal;
    if (name == "journal_burst") return journal_burst;
    if (name == "journal_bulk_equal") return journal_bulk_equal;
    if (name == "hidden_coupling") return hidden_coupling;
    if (name == "storage_before_pass") return storage_before_pass;
    if (name == "dissemination_slices") return dissemination_slices;
    if (name == "dissemination_gaps") return dissemination_gaps;
    if (name == "dissemination_entity_chains") return dissemination_entity_chains;
    if (name == "app_space_full") return app_space_full;
    if (name == "kinetic_span_rest") return kinetic_span_rest;
    if (name == "run_condition_cadence") return run_condition_cadence;
    if (name == "tier_phase") return tier_phase;
    if (name == "hub_round_trip") return hub_round_trip;
    if (name == "kinetic_step_fixed") return kinetic_step_fixed;
    if (name == "kinetic_account") return kinetic_account;
    if (name == "kinetic_partition") return kinetic_partition;
    if (name == "slow_tier_runs") return slow_tier_runs;
    if (name == "kinetic_cap_net") return kinetic_cap_net;
    if (name == "kinetic_net_hits") return kinetic_net_hits;
    if (name == "kinetic_net_lines") return kinetic_net_lines;
    if (name == "app_tick_published") return app_tick_published;
    return {};
}

}  // namespace

TEST_CASE("usecase:100357: every acceptance criterion of ase-ecs holds, breaks under its counter probe and holds for every draw") {
    // The scope of the hook run (acceptance_scope.hpp, run_scope; physics 2026-12-19): lane_share divides the CPU
    // seconds of the process by wall x affinity cores, so on the build cores 0-9 every foreign build thread lowers its
    // sample without a change to the App (19:02 0.483, 19:44 0.539, same tree). The unit hook judges it as a budget
    // scenario on the reserved cores 10-13 into budget.json, and every other criterion into verdict.json.
    const acc::RunScope scope = acc::run_scope();
    const std::vector<acc::Criterion> criteria = acc::scoped(acc::load_criteria(ASE_ECS_ACCEPTANCE_DIR), scope);
    // A named scope that finds none of its criteria judges nothing: it writes its verdict with no criterion and ends
    // green (the draft run of 2026-12-21 00:15:47 stood red on REQUIRE in 0.0 s, judging nothing: its only draft,
    // AC-AVT-ECS-0019, is a budget scenario the draft run skips). A run without a scope and no criterion stays red.
    if (criteria.empty() && !scope.only.empty()) {
        const std::string none =
            acc::write_verdict(ASE_ECS_ACCEPTANCE_DIR, "ase-ecs", ASE_ACCEPTANCE_BUILD, criteria, {}, scope.file);
        REQUIRE_MESSAGE(none.empty(), "the verdict of a scope without a criterion did not land: " << none);
        return;
    }
    REQUIRE(!criteria.empty());
    std::vector<acc::Outcome> outcomes(criteria.size());
    std::vector<acc::Outcome> unfinished(criteria.size());
    for (acc::Outcome& outcome : unfinished) {
        outcome.fault = "the run did not finish: ended by the ctest timeout or a crash before its verdict";
    }
    const std::string pending =
        acc::write_verdict(ASE_ECS_ACCEPTANCE_DIR, "ase-ecs", ASE_ACCEPTANCE_BUILD, criteria, unfinished, scope.file);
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
        acc::write_verdict(ASE_ECS_ACCEPTANCE_DIR, "ase-ecs", ASE_ACCEPTANCE_BUILD, criteria, outcomes, scope.file);
    CHECK_MESSAGE(written.empty(), "the verdict did not land: " << written);
}
