/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        app.cpp
 * @brief       Application assembly and the tick loop that drives it
 * @description Builds the world from kernel, modules and plugins, then runs
 *              the schedules through TickScheduler. This is where a process
 *              becomes an ASE application: everything above it registers
 *              systems, everything below it only stores or sorts them.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @design      DSGN_016
 * @category    ecs/module
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @created     2025-12-01
 * @modified    2026-12-24
 * @version     00.01.17.00103 [refine]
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

#include <ase/ecs/app.hpp>
#include <ase/ecs/components/app/request/ecs_app_req_schd_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_mod_ent_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_mod_peak_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_mod_rnd_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_mod_tim_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_net_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_shtd_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_tick_comp.hpp>
#include <ase/ecs/components/app/state/ecs_app_sta_tim_comp.hpp>
#include <ase/ecs/components/app/tag/ecs_app_quit_req_tag.hpp>
#include <ase/ecs/components/app/tag/ecs_app_rgn_gate_tag.hpp>
// The run conditions a module binds to its systems, asked before every tick (PLAN_ASE_TICK T.7 point 7).
#include <ase/ecs/run_condition.hpp>
#include <ase/ecs/run_shuffle.hpp>
#include <ase/ecs/slice_cursor.hpp>
#include <ase/ecs/destroy_defer.hpp>
#include <ase/ecs/journal_release.hpp>
// The journal of one tick with its lane resolved once (P1226): its hold, created and emplaced here
#include <ase/ecs/journal_bulk.hpp>
#include <ase/ecs/level_lane.hpp>
#include <ase/ecs/pass_state.hpp>
// Region domain gate: the RegionRect seam row (L0) is the coverage signal
#include <ase/types/region_wire.hpp>
#include <ase/log/log.hpp>
#include <ase/log/log_lifecycle.hpp>  // log::shutdown when the App goes down
#include <ase/ecs/internal/boot_logger.hpp>
#include <ase/ecs/internal/dependency_sorter.hpp>
#include <ase/ecs/internal/level_plan.hpp>
#include <ase/ecs/internal/level_pool.hpp>
#include <ase/ecs/internal/shutdown_sequence.hpp>
#include <ase/ecs/internal/system_access.hpp>
#include <ase/ecs/internal/tick_scheduler.hpp>

#include <ase/platform/sleep.hpp>
#include <ase/utils/clock.hpp>

#include <algorithm>
#include <csignal>
#include <string>
#include <unordered_map>

// Signal delivery through a descriptor instead of a handler (see the block in the anonymous
// namespace). <csignal> stays for sigset_t and the SIG* names; the three headers below are POSIX
// and carry signalfd/read/close/pthread_sigmask.
#include <pthread.h>
#include <atomic>
#include <memory>
#include <sys/resource.h>  // getrusage(RUSAGE_THREAD): the waiting of a slow system beside its computing
#include <time.h>          // clock_gettime(CLOCK_THREAD_CPUTIME_ID): the exact CPU time of the thread (P0965)
#include <sys/signalfd.h>
#include <unistd.h>

namespace ase::ecs {

namespace {

/**
 * THE DISSEMINATION RUNS IN SLICES (PLAN_ASE_TICK T.7 point 2 "Zeitscheiben fuer Cyclic und Tactical",
 * AC-AVT-ADP-GODOT-0004, AC-AVT-ECS-0007). The Cyclic tier runs Dissemination once per second with the interval of
 * the tier as dt; in one pass its systems cost 5 to 8 ms (adapter run 2026-12-10 06:07, ase-adp-godot budget, frame
 * 191: tick_us 17253 against the frame budget of 16700, of it ase-terrain@Dissemination 1111, ase-hydro 960,
 * ase-gis 758, ase-ephemeris 566, ase-pedosphere 494, ase-hub 486, ase-genetics 396 us). The scheduler still hands
 * the App one run of Dissemination per interval (AC-AVT-ECS-0004, 0012 stay as they are); the App lays the systems
 * of that one run over DISSEMINATION_SLICES passes: the pass the run falls into takes the first slice, every
 * following pass one more, right after its real-time tiers and before its game-time events and Conclusion, the
 * place the Cyclic tier holds in a pass. Every system runs exactly once per interval (a sliced system, declare_sliced,
 * once per slice with one part of its set, every element once per interval), in the order of the schedule,
 * with the dt of the tier; nothing is skipped, nothing frozen, no system runs twice.
 *
 * The slices keep the order of the schedule and hold whole units: a system never runs in an earlier slice than any
 * system before it, and the systems of one unit (calculate, then publish) run in one pass, so Conclusion never
 * stands between two of them. Three layouts were measured on 2026-12-10: cuts only where no unit stands on both
 * sides gave 561/1/6/2/3/1/56/91 of 721 systems (the units interleave over the first 561 places); whole units laid
 * by their time out of the order of the schedule aborted the kernel budget run of 06:59 on a component laid twice
 * (entt sparse_set, "Slot not available"); cuts inside a unit in the order of the schedule let readers see a half
 * round (adapter budget run 07:12: 121 HUB_NOT_FOUND of HUB_HYDR_CHK_TABLE in TerrainHubChkGndwSynSystem and 121 of
 * HUB_HYDR_CHK in AtmoHubHydEvapSyncSystem, none in the run of 07:08 with whole units). Under both rules units that
 * interleave lay into one slice (7/0/0/0/0/0/0/714), so the sorter lays them one behind the other (lay_chains,
 * register B4402). A unit whose systems frame the whole schedule (first and last more than half of it apart: ase-hub
 * opens Dissemination with its restore and closes it with its broadcast and its dirty release) carries no share:
 * each of its systems runs in the slice of the next system after it. Before Preservation and Observation of the
 * tier run, and before the next Dissemination begins, the round in flight is finished in that pass, so every reader
 * of the tier still sees the whole Dissemination of its second (Preservation 10 and Observation 19 fixed steps after
 * it, tick_scheduler.cpp).
 *
 * The share of a unit is its catalogued cost (SystemAccessRow::round_us, register B4413), a number of the build: a
 * system runs in the same slice on every machine and in every round, so the same start state gives the same new state
 * (ARCH_ASE_SCHEDULE 6.1a rule 0). The time measured on this machine is named beside it in the log and moves nothing.
 *
 * Only an App that drives a running world slices: the embedded host (APP_LIFE_HOST) and the tier servers through
 * App::run(). A test that calls tick() on its own App keeps the one run per interval in one pass.
 */
using internal::DISSEMINATION_SLICES;

/**
 * THE SYSTEMS OF ONE PASS (PLAN_ASE_TICK T.7 point 3, AC-AVT-ADP-GODOT-0004): the per-unit rows name unit@schedule
 * and the rising line names only a new longest run, so a pass over the frame budget did not say which systems held
 * it. Every system run of the pass is noted here (its info, schedule and time); Conclusion, the last schedule of
 * every pass, names the costliest of them in one line when the pass summed more than PASS_SYSTEMS_NAMED_US, and
 * clears the note. A measurement only: it changes no run, no order and no dt.
 */
constexpr uint64_t PASS_SYSTEMS_NAMED_US = 16700u;  // the frame budget of AC-AVT-ADP-GODOT-0004
constexpr size_t PASS_SYSTEMS_NAMED = 16u;
struct PassSystemsNote {
    ase::containers::Vector<const internal::SystemInfo*> info;
    ase::containers::Vector<uint32_t> sched;
    ase::containers::Vector<uint64_t> us;
    ase::containers::Vector<uint8_t> read;      // 1: the run carries a thread reading (SYSTEM_WAIT_NAMED_US)
    ase::containers::Vector<uint64_t> win_us;   // wall time of the window the reading covers
    ase::containers::Vector<uint64_t> cpu_us;   // CPU time of the thread in that window
    ase::containers::Vector<uint64_t> off_us;   // wall time of the window the thread stood off the core
    ase::containers::Vector<uint64_t> vcsw;     // voluntary switches: the thread blocked (lock, file, sleep)
    ase::containers::Vector<uint64_t> ivcsw;    // involuntary switches: the system took the core
    ase::containers::Vector<uint64_t> faults;   // page faults, minor and major
    ase::containers::Vector<uint64_t> majflt;   // of them the major ones: a page read in from disk or swap
    uint64_t sum_us = 0u;
    /* THE FRAME AROUND THE SYSTEMS, LEVEL BY LEVEL (register P1196, F2079, AC-AVT-ADP-GODOT-0004): the godot budget
     * run 1797827348 read cpu_us=51665 for a host tick whose units summed 23535 us, and no counter named where the
     * rest went. Every level of the pass adds the wall time of its run (hand-out, lanes, join) and of the three parts
     * of its end on the calling thread: the lane births, the level ends of the libraries (the hub journal) and the
     * lane journal. The line of a pass over the frame budget names them beside the summed system time. */
    uint64_t level_run_us = 0u;      // wall time of the levels from their hand-out to the join
    uint64_t level_births_us = 0u;   // apply_lane_births: the entities the members created through their journals
    uint64_t level_ends_us = 0u;     // the level ends the libraries filed (LevelEndBook)
    uint64_t level_journal_us = 0u;  // apply_lane_journal: the structural changes the members kept
    uint64_t levels = 0u;            // the levels of the pass
    /* THE REST OUTSIDE THE LEVELS, SCHEDULE BY SCHEDULE (register B4747, AC-AVT-KERNEL-0002): pass 833 of the kernel
     * budget runs of 2026-12-23 22:10 and 22:40 stood 42 ms outside the levels and their ends with no time stolen,
     * and nothing named the step of the App that took it. Every outer schedule run notes its wall time from entry to
     * return and the part of it outside the levels and their ends; the fold names the run with the largest part and
     * the time between the schedule runs, from the first schedule run of the pass to the fold. */
    int64_t pass_begin_ns = 0;         // monotonic clock at the entry of the first schedule run of the pass
    int64_t run_begin_ns = 0;          // monotonic clock at the entry of the outer schedule run in flight, 0 for none
    uint64_t run_levels_base_us = 0u;  // the level and level end time of the pass at that entry
    uint64_t sched_wall_us = 0u;       // wall time of the outer schedule runs of the pass, entry to return
    uint64_t sched_rest_us = 0u;       // of it, the time outside the levels and their ends
    uint64_t rest_top_us = 0u;         // the largest such time of one schedule run
    uint32_t rest_top_sched = 0u;      // the schedule of that run
    uint32_t sched_runs = 0u;          // the outer schedule runs of the pass
    /* THE STEPS OF A RUN, SUMMED OVER THE PASS (register B4749, AC-AVT-KERNEL-0002): pass 833 of the kernel budget run
     * of 2026-12-23 23:15:17 stood 35425 us of one Dissemination run outside the levels with 72 us between the runs,
     * so the time lies in a step of run_schedule itself. Each step is clocked on every run and named at the fold. */
    uint64_t step_lay_us = 0u;     // lay_announced_pass_states before the run
    uint64_t step_choose_us = 0u;  // the gates that choose the runs and their dt
    uint64_t step_tick_us = 0u;    // tick_runs whole, its levels and the runs that tick alone
    uint64_t step_merge_us = 0u;   // the slice time, the merge onto the pass rows and the Conclusion batch
    uint64_t step_rows_us = 0u;    // the module rows after the run
    uint64_t step_settle_us = 0u;  // settle_pass_states on the way out of the run
    // THE OWN WORK OF TICK_RUNS (register P1631, AC-AVT-KERNEL-0002): kernel run of 23:38, pass 833 held 38.5 ms in
    // tick beyond its levels and their ends while every system run summed to 19.9 ms; two of its own steps are read
    uint64_t tick_present_us = 0u;     // refresh_present reading every storage anew after the storage count moved
    uint64_t tick_present_reads = 0u;  // how often it read them
    uint64_t tick_plan_us = 0u;        // plan_for, the level plan of each schedule run
    // THE SYSTEMS THAT TICK ALONE (register P1662, AC-AVT-KERNEL-0002): a run ticked alone stands outside every level,
    // so its time is part of the rest outside the levels; kernel pass 291 of 00:01:28 held 13303 us there with no
    // storage read and 557 us of level plans
    uint64_t tick_alone_us = 0u;           // the systems that ticked alone
    uint64_t tick_alone_runs = 0u;         // how many runs ticked alone
    uint64_t tick_alone_top_us = 0u;       // the costliest of them
    const char* tick_alone_top = nullptr;  // its name
};

/** The microseconds since a monotonic clock reading (register B4749). */
uint64_t micros_since(int64_t begin_ns) {
    return static_cast<uint64_t>((utils::monotonic_nanos() - begin_ns) / utils::NANOS_PER_MICRO);
}

/** The level and level end time the pass has summed so far (PassSystemsNote, register P1196). */
uint64_t level_frame_us(const PassSystemsNote& note) {
    return note.level_run_us + note.level_births_us + note.level_ends_us + note.level_journal_us;
}

/** Adds the schedule run in flight to the rest of the pass and closes it (register B4747). */
void note_schedule_rest(PassSystemsNote& note, uint32_t sched) {
    if (note.run_begin_ns == 0) {
        return;
    }
    const uint64_t wall_us =
        static_cast<uint64_t>((utils::monotonic_nanos() - note.run_begin_ns) / utils::NANOS_PER_MICRO);
    const uint64_t frame_us = level_frame_us(note);
    const uint64_t levels_us = frame_us > note.run_levels_base_us ? frame_us - note.run_levels_base_us : 0u;
    const uint64_t rest_us = wall_us > levels_us ? wall_us - levels_us : 0u;
    note.sched_wall_us += wall_us;
    note.sched_rest_us += rest_us;
    note.sched_runs += 1u;
    if (rest_us > note.rest_top_us) {
        note.rest_top_us = rest_us;
        note.rest_top_sched = sched;
    }
    note.run_begin_ns = 0;
}

/**
 * THE STEADY SHARE OF EVERY SYSTEM (register B4738, AC-AVT-ECS-0028, AC-AVT-ECS-0007): the unit rows sum unit@schedule
 * over the run and the lines above name a system only in a pass over the frame budget or at a new peak, so a unit
 * carried by steady load named none of its systems (kernel budget verdict of 2026-12-23 21:06: ase-pl-flora@Reception
 * 478 us mean over 900 runs, no flora system in any line). Conclusion adds each system run of the pass to its cell
 * here, on the times the note already holds and without a clock read; shutdown names, per unit@schedule, the costliest
 * systems with their mean over the runs of the unit, so that the means sum to the unit mean, and their worst run.
 */
constexpr size_t STEADY_SYSTEMS_NAMED = 8u;
struct SystemSteadyCell {
    const internal::SystemInfo* info = nullptr;
    uint32_t sched = 0u;
    uint64_t sum_us = 0u;
    uint64_t worst_us = 0u;
};
struct SystemSteadyBook {
    ase::containers::HashMap<const internal::SystemInfo*, uint32_t> at;  // the place in cells plus one, 0 unseen
    ase::containers::Vector<SystemSteadyCell> cells;
};

/**
 * WAITING IS NAMED BESIDE COMPUTING (PLAN_ASE_TICK, AC-AVT-ADP-GODOT-0004, register P0963): waiting holds the frame
 * as long as computing does, and a line that names only the wall time of a system cannot tell the two apart. The
 * budget run of 2026-12-16 named CalendarHubArcSyncSystem@Integration=6927 for a system of seven hub reads that took
 * 32 us in the next pass, and nothing in the line said whether its thread computed, blocked on a lock or lost the
 * core. A system run longer than SYSTEM_WAIT_NAMED_US therefore takes the reading of its thread from
 * getrusage(RUSAGE_THREAD): CPU time, the wall time off the core, voluntary and involuntary switches and page faults.
 * The reading covers the window since the last mark, the start of the schedule run or the last system read, which
 * the slow system fills almost alone. One reading per schedule run and one per slow system: the 2280 runs of a
 * pass take no reading each. A measurement only: it changes no run, no order and no dt.
 */
constexpr uint64_t SYSTEM_WAIT_NAMED_US = 1000u;

/**
 * The free places of the entity storage laid before a level, per entity the most one tick of its creator created
 * (F2079, F2089): twice that stands free, so a creator that once doubles its births still recycles laid places and
 * grows nothing its readers read. A creator above it is caught after the level and ticks alone (tick_runs).
 */
constexpr uint64_t LAID_FREE_PER_BORN = 2u;

// THE FRONT ROOM OF A DIRECT CREATOR (register B4380): a system that creates through the registry and through the journal
// in one tick takes the free places at the head with the one and its birth slice with the other. This many places stand
// free between the head and the slice before its first burst is measured, so the head never walks into a place the
// journal handed out. They stay free and are laid once, so they are a distance and no bound on what it creates
constexpr size_t DIRECT_FRONT_PLACES = 1024u;

// The bytes of one cache line: what one lane writes while a level runs stands on lines no other lane writes (B4369)
constexpr size_t LANE_CACHE_LINE_BYTES = 64u;

// A kept hash set with fewer than one entry per this many buckets is emptied entry by entry: its clear writes every
// bucket, eight bytes each, and one large level leaves it many buckets for the rest of the run (B4369)
constexpr size_t LANE_SET_SPARSE_BUCKETS = 32u;

/** The part of the hand-out cost one reading may move it by: an eighth, so a preempted level never sets it (B4354). */
constexpr uint64_t DISPATCH_STEP_PART = 8u;

/**
 * The time a level needs on its lanes with nothing lost: its longest member, or the time of all of them shared by the
 * lanes that tick them, whichever is longer.
 */
constexpr uint64_t lanes_need_us(uint64_t sum_us, uint64_t longest_us, uint64_t members, uint64_t lanes) noexcept {
    const uint64_t sharing = members < lanes ? members : lanes;
    const uint64_t shared_us = sharing > 0u ? sum_us / sharing : sum_us;
    return shared_us > longest_us ? shared_us : longest_us;
}

struct ThreadReading {
    int64_t wall_ns = 0;
    uint64_t cpu_us = 0u;
    uint64_t vcsw = 0u;
    uint64_t ivcsw = 0u;
    uint64_t faults = 0u;
    /* A PAGE-IN IS NO LOCK (register B3907): a major fault reads its page from disk or swap and the thread sleeps
     * off the core with a voluntary switch, as on a lock; IngleHostFuelExptSystem stood 11343 of 14457 us off the
     * core with 9 blocks and 2 faults while the swap was full (tape 1797497584). The sum above cannot tell the two
     * apart, so the major faults stand apart beside it. */
    uint64_t majflt = 0u;
};

/** The microseconds the calling thread has stood on a core (CLOCK_THREAD_CPUTIME_ID, register P0965); 0 unread. */
uint64_t thread_cpu_us() {
    timespec thread_cpu{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &thread_cpu) != 0) {
        return 0u;
    }
    return static_cast<uint64_t>(thread_cpu.tv_sec) * static_cast<uint64_t>(utils::NANOS_PER_SECOND / utils::NANOS_PER_MICRO) +
           static_cast<uint64_t>(thread_cpu.tv_nsec) / static_cast<uint64_t>(utils::NANOS_PER_MICRO);
}

ThreadReading thread_reading() {
    ThreadReading reading;
    reading.wall_ns = utils::monotonic_nanos();
    /* THE CPU TIME COMES FROM THE THREAD CLOCK (register P0965): getrusage scales utime and stime to the runtime at
     * its own pace, so a window of a few milliseconds read 1992 us of CPU over 1610 us of wall time and 4099 us off
     * the core with no switch at all (kernel budget run 1797458334). CLOCK_THREAD_CPUTIME_ID reads the runtime of
     * the thread itself; getrusage gives only the switches and faults, which it counts exactly. */
    constexpr uint64_t MICROS_PER_SECOND = 1000000u;
    constexpr uint64_t NANOS_PER_MICRO = 1000u;
    timespec thread_cpu{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &thread_cpu) == 0) {
        reading.cpu_us = static_cast<uint64_t>(thread_cpu.tv_sec) * MICROS_PER_SECOND +
                         static_cast<uint64_t>(thread_cpu.tv_nsec) / NANOS_PER_MICRO;
    }
    rusage usage{};
    if (::getrusage(RUSAGE_THREAD, &usage) != 0) {
        return reading;
    }
    reading.vcsw = static_cast<uint64_t>(usage.ru_nvcsw);
    reading.ivcsw = static_cast<uint64_t>(usage.ru_nivcsw);
    reading.faults = static_cast<uint64_t>(usage.ru_minflt + usage.ru_majflt);
    reading.majflt = static_cast<uint64_t>(usage.ru_majflt);
    return reading;
}

/** The round of one Dissemination run laid over several passes; one per App, in the context of its registry. */
struct DissSliceRound {
    bool on = false;                         // this App slices (embedded host, or a tier server in run())
    bool pending = false;                    // a round is in flight: slice next has not run yet
    bool filtered = false;                   // run_schedule runs only the systems of slice next
    float dt = 0.0f;                         // the dt the scheduler handed this run: the interval of the tier
    float pass_s = 0.0f;                     // the shortest pass since the last round began in seconds, 0: none yet
    uint32_t passes = 0u;                    // the passes counted since the last round began, 0: none yet
    float shortest_s = 0.0f;                 // pass_s of the interval the plan of this round was counted from
    uint32_t next = 0u;                      // the slice the next pass runs
    uint32_t slices = 0u;                    // slices of this round (the last may be empty)
    uint64_t started_tick = 0u;              // the tick the round began in: its first slice ran there
    uint64_t serial = 0u;                    // the round laid last, counted from 1: EcsAppStaModTimComponent::rounds
    uint64_t laid = 0u;                      // the slice sizes of the plan last named in the log, packed
    size_t deps_of = SIZE_MAX;               // the system count the dependencies below were read for
    ase::containers::Vector<ase::containers::Vector<uint32_t>> deps;  // run_after of every system, as places
    ase::containers::Vector<uint32_t> plan;  // the slice of every system of Dissemination, in schedule order
    ase::containers::Vector<uint8_t> admitted;  // a sliced system its run condition admitted in slice 0 of this round
    ase::containers::Vector<double> weight_us;  // by place, the catalogued cost of a round: what the plan lays by (B4413)
    // the time every system of Dissemination took over the round in flight, by place, summed over its slices, and the
    // sum over the whole rounds since the plan was named last: told in the log, read by no plan
    ase::containers::Vector<double> round_us;
    ase::containers::Vector<double> taken_us;
    uint32_t taken_rounds = 0u;
    // the time of every slice over those rounds, booked where it ran: a sliced system runs in every slice, so the time
    // of its chain is no time of the slice the chain lies in (register B4413)
    ase::containers::Vector<double> slice_us;
};

/**
 * The slice of every system of a schedule (in schedule order): units[i] the unit of system i, cost[i] the catalogued
 * cost of its unit in a round, deps[i] the places of the systems it runs after. Whole units go to the slices by the
 * midpoint of their share of the summed time, units whose places overlap as one block by the midpoint of their summed
 * share (P1186), never before a system it runs after or one before it in the schedule, and the systems of a unit that
 * frames the schedule (first and last more than n / 2 apart) each into the slice of the next system.
 */
void lay_slice_plan(const ase::containers::Vector<uint32_t>& units, const ase::containers::Vector<double>& cost,
                    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& deps, uint32_t slices,
                    ase::containers::Vector<uint32_t>& plan) {
    const size_t n = units.size();
    plan.clear();
    plan.resize(n, 0u);
    if (n == 0u || slices <= 1u) {
        return;
    }
    // the first and last place of every unit, through the sorted (unit, place) pairs
    ase::containers::Vector<uint64_t> keyed;
    keyed.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        keyed.push_back((static_cast<uint64_t>(units[i]) << 32u) | static_cast<uint64_t>(i));
    }
    std::sort(keyed.begin(), keyed.end());
    ase::containers::Vector<uint32_t> first(n, 0u);   // the first place of the unit of system i
    ase::containers::Vector<uint32_t> last(n, 0u);    // the last place of the unit of system i
    ase::containers::Vector<uint8_t> frame(n, 0u);    // system i belongs to a unit that frames the schedule
    size_t run_begin = 0u;
    for (size_t k = 0; k < n; ++k) {
        if (k + 1u != n && (keyed[k + 1u] >> 32u) == (keyed[k] >> 32u)) {
            continue;
        }
        const auto first_place = static_cast<uint32_t>(keyed[run_begin] & 0xFFFFFFFFu);
        const auto last_place = static_cast<uint32_t>(keyed[k] & 0xFFFFFFFFu);
        for (size_t b = run_begin; b <= k; ++b) {
            first[static_cast<size_t>(keyed[b] & 0xFFFFFFFFu)] = first_place;
            last[static_cast<size_t>(keyed[b] & 0xFFFFFFFFu)] = last_place;
        }
        run_begin = k + 1u;
    }
    for (size_t i = 0; i < n; ++i) {
        frame[i] = 2u * static_cast<size_t>(last[i] - first[i]) > n ? 1u : 0u;
    }
    // the systems of every unit, at its first place: the weight of a unit not measured yet
    ase::containers::Vector<uint32_t> members(n, 0u);
    for (size_t i = 0; i < n; ++i) {
        members[first[i]] += 1u;
    }
    // the summed time of the chains: every unit counted once, at its first place
    double total = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (frame[i] == 0u && first[i] == i) {
            total += cost[i] > 0.0 ? cost[i] : static_cast<double>(members[i]);
        }
    }
    /* UNITS WHOSE PLACES OVERLAP ARE LAID AS ONE BLOCK (register P1186, AC-AVT-ECS-0015). A slice never leaves the order
     * of the schedule and a unit moves whole, so two units whose places interleave share one slice whatever their own
     * share says. Laid one by one, each by the midpoint of its own share, the raise below lifted such a block to the
     * slice of its latest unit and every unit behind it along (adapter run 1798023849: the interleaved chains of ase-gis
     * over places 225 to 449 went to slice 4, places 450 to 553 behind them, 329 systems in one slice and slices 1 to 3
     * empty). The block goes by the midpoint of the summed share of its units, in the order of their first place, so it
     * takes the slice its weight lies in and the units behind it keep their own. */
    double before = 0.0;
    ase::containers::Vector<uint32_t> heads;  // the first places of the units of the block being laid
    double block_cost = 0.0;
    uint32_t block_last = 0u;
    const auto lay_block = [&]() {
        const double mid = total > 0.0 ? (before + 0.5 * block_cost) / total : 0.0;
        auto slice = static_cast<uint32_t>(mid * static_cast<double>(slices));
        slice = slice < slices ? slice : slices - 1u;
        for (const uint32_t head : heads) {
            plan[head] = slice;
        }
        before += block_cost;
        heads.clear();
        block_cost = 0.0;
    };
    for (size_t i = 0; i < n; ++i) {
        if (frame[i] != 0u || first[i] != i) {
            continue;
        }
        if (!heads.empty() && i > block_last) {
            lay_block();
        }
        heads.push_back(static_cast<uint32_t>(i));
        block_cost += cost[i] > 0.0 ? cost[i] : static_cast<double>(members[i]);
        block_last = heads.size() == 1u || last[i] > block_last ? last[i] : block_last;
    }
    if (!heads.empty()) {
        lay_block();
    }
    for (size_t i = 0; i < n; ++i) {
        if (frame[i] == 0u) {
            plan[i] = plan[first[i]];
        }
    }
    // a framing system into the slice of the next system after it, the last slice after the last one
    uint32_t next_slice = slices - 1u;
    for (size_t i = n; i-- > 0u;) {
        if (frame[i] != 0u) {
            plan[i] = next_slice;
        } else {
            next_slice = plan[i];
        }
    }
    // never before what it runs after, never before a system the schedule puts ahead of it, and a unit moves whole
    // (see DissSliceRound above for the layouts measured): raise until nothing moves
    for (size_t round = 0; round <= n; ++round) {
        bool moved = false;
        for (size_t i = 1; i < n; ++i) {
            if (plan[i] < plan[i - 1u]) {
                plan[i] = plan[i - 1u];
                moved = true;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            for (const uint32_t d : deps[i]) {
                if (d < n && plan[d] > plan[i]) {
                    plan[i] = plan[d];
                    moved = true;
                }
            }
        }
        for (size_t i = 0; i < n; ++i) {
            if (frame[i] == 0u && plan[i] > plan[first[i]]) {
                plan[first[i]] = plan[i];
                moved = true;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            if (frame[i] == 0u && plan[i] != plan[first[i]]) {
                plan[i] = plan[first[i]];
                moved = true;
            }
        }
        if (!moved) {
            break;
        }
    }
    /* NO EMPTY SLICE BETWEEN TWO LAID ONES (register P1186, AC-AVT-ECS-0027). A block heavier than the share of one
     * slice takes the slice its midpoint lies in, so the slice before it can stay empty, and the raise above can lift
     * a chain over slices nothing else holds (run 1798033384: 223/0/228/0/104/292/6/143 over 996 systems): such a
     * pass of the round runs no system at all while the slices beside it carry the whole load. The slices in use are
     * renumbered in their order from 0 on. The renumbering keeps every relation the plan holds: a system never before
     * the one ahead of it in the schedule or one it runs after, and a unit in one slice; only the empty slices between
     * go, and the slices left over stay empty at the end of the round. */
    ase::containers::Vector<uint32_t> rank(slices, 0u);
    for (size_t i = 0; i < n; ++i) {
        rank[plan[i] < slices ? plan[i] : slices - 1u] = 1u;
    }
    uint32_t used = 0u;
    for (uint32_t s = 0; s < slices; ++s) {
        const uint32_t taken = rank[s];
        rank[s] = used;
        used += taken;
    }
    for (size_t i = 0; i < n; ++i) {
        plan[i] = rank[plan[i] < slices ? plan[i] : slices - 1u];
    }
}

/**
 * The slices of a round (register B4411, AC-AVT-PLANT-0001): as many as passes fit into the interval of the tier, at
 * most DISSEMINATION_SLICES. A round with more slices than passes is finished by the begin of the next one, so slicing
 * spreads nothing there; and a chain the plan moves from slice 0 of one round into a further slice of the next did not
 * run at all in the pass between them: at one pass a second a stand of ase-plant kept the stage of the pass before at
 * the mark of its growth time. `passes` is the count of passes the last interval ran (register P1186): a round counted
 * by the shortest pass took as many slices as that one pass fitted into the interval, and when the passes after it
 * ran longer the slices left over all ran in the one pass the next round fell due in (seven hand-outs of ase-gis in one
 * tick of the adapter run of 07:00:18, 40197 us of Dissemination). The count holds what the interval ran, so one long
 * pass in a run of short ones takes one slice away and packs no round together; without a pass counted yet the round
 * takes every slice.
 */
uint32_t slices_of_round(uint32_t passes) {
    if (passes == 0u) {
        return DISSEMINATION_SLICES;
    }
    return passes >= DISSEMINATION_SLICES ? DISSEMINATION_SLICES : passes;
}

/**
 * The passes the first round can count on (register P1422, AC-AVT-GIS-0187): the first round counted no interval, so
 * its pass count says nothing (P1186), but the length of the pass it began in is measured. A pass that spans the whole
 * interval of the tier leaves room for one slice: the next round falls due by the next pass, and eight slices laid
 * there ran the round over eight intervals, so a sliced system wrote the parts before the slice of its calculation
 * only eight intervals later (a run at frame 1 s: the soil under a body never stood within 8 s). Shorter passes give
 * the number that fits, rounded to the nearest whole pass; without a measured pass the round takes every slice.
 */
uint32_t first_round_passes(float interval_s, float pass_s) {
    if (!(pass_s > 0.0f) || !(interval_s > 0.0f)) {
        return 0u;
    }
    const auto fit = static_cast<uint32_t>(interval_s / pass_s + 0.5f);
    return fit == 0u ? 1u : fit;
}

/** The round of the registry, or nullptr while this App does not slice. A host-owned App slices from its first run. */
DissSliceRound* slice_round(Registry& registry, bool host_owned) {
    DissSliceRound* round = registry.ctx().find<DissSliceRound>();
    if (round == nullptr && host_owned) {
        round = &registry.ctx().emplace<DissSliceRound>();
        round->on = true;
    }
    return round != nullptr && round->on ? round : nullptr;
}

/**
 * THE PARALLEL PASS (F2079, 05-TASKREGISTER lines 786-792, operator order 2026-12-17 17:48). run_schedule chooses the
 * systems of a run on the calling thread, in serial order, exactly as the serial loop did (enabled, slice, region
 * gate, run condition: its predicates read only their own counters, run_condition.hpp). The chosen runs then tick
 * level by level (internal/level_plan.hpp): the systems of one level share no storage, context entry or hub write,
 * so their order inside the level changes no result, and every pair that conflicts keeps its serial order. A level
 * runs on the lanes of the LevelPool, which reads their number from the cores the operating system lets the process
 * use; with one core the runs tick in serial order on the calling thread, the forced serial run of the counter probe.
 * Nothing here takes a lock in a system or starts a thread in one.
 */
struct SystemRun {
    System* system = nullptr;
    const internal::SystemInfo* info = nullptr;  // its registration row; nullptr: it ticks without attribution
    uint32_t index = 0u;                         // its place in the serial order of the schedule
    float dt = 0.0f;                             // the dt its run condition handed it
    bool cursor = false;                         // a sliced system: its SystemSliceCursor is laid right before it
    uint32_t cursor_slice = 0u;
    uint32_t cursor_slices = 1u;
    // the measurement of its tick, merged into the pass rows in serial order after the last level
    uint64_t us = 0u;
    // the time its thread stood on a core during the tick (CLOCK_THREAD_CPUTIME_ID): beside us it tells a lane that
    // computed from one that waited for a core, which the wall time alone never shows (F2079, AC-AVT-ECS-0019)
    uint64_t cpu_us = 0u;
    uint64_t cpu_wall_us = 0u;  // the wall time of the tick when a worker lane read cpu_us, else 0
    bool slow = false;
    ThreadReading window;
    uint64_t born = 0u;
    uint64_t gone = 0u;
    uint64_t pools = 0u;
};

/** The levels of one schedule, built for one list of systems in one order. */
struct SchedulePlan {
    uint64_t key = 0u;                           // the names of the systems of the schedule, in order
    internal::LevelPlan plan;
    ase::containers::Vector<uint8_t> ticked;     // the system ticked once since the plan was built
    ase::containers::Vector<uint8_t> ready;      // every storage its sets name exists in the registry
    ase::containers::Vector<uint64_t> asked_at;  // the storage count its readiness was last asked at
    ase::containers::Vector<uint64_t> last_us;   // the time its last tick took, alone or on a lane
    ase::containers::Vector<uint64_t> born_most; // the most entities one of its ticks created, alone or on a lane
    ase::containers::Vector<uint64_t> head_most; // per level: the most places creates outside the journal took at the
                                                 // head of the free list while its members ticked (S0222)
    ase::containers::Vector<uint8_t> live_moved;  // its level changed the live count without a creator in its last pass
    ase::containers::Vector<uint64_t> live_moves; // the passes its level did so since the plan was built
};

/** One structural change a level member kept for the level end (journal.hpp, ecs::journal). */
struct LaneJournalEntry {
    LaneJournalKind kind = LaneJournalKind::Destroy;
    Entity entity = NullEntity;
    uint32_t storage = 0u;              // Remove: the id of the storage the component goes from
    uint32_t births = 0u;               // Create of a birth block (P1508): its births; 0 for a single create
    LaneJournalApply apply = nullptr;   // Emplace: lays the component from the bytes the entry carries
    uint64_t payload = 0u;              // Emplace: where they begin in the byte store; a block: its first record
    Registry::common_type* mark = nullptr;  // Destroy: the one storage that still holds it (journal_release.hpp)
};

/**
 * One birth of a birth block (journal_bulk.hpp create_block, register P1508), in the byte store of its lane with the
 * packed parts behind it. The records of one block are chained: rows the member keeps between two births lay their
 * bytes between the records, so each record names where the next one begins.
 */
struct LaneBlockBirth {
    Entity entity = NullEntity;         // the place the birth took, live from the level end on
    uint32_t size = 0u;                 // the bytes of its packed parts behind the record
    LaneJournalApply apply = nullptr;   // lays the parts on the entity at the level end
    uint64_t next = 0u;                 // where the next record of the block begins; 0 behind the last one
};

/** The entries one system kept in one level: a system ticks on one lane, so they stand together there (B4369). */
struct LaneJournalSegment {
    uint32_t place = 0u;  // the serial place of the system that made them: the order the journals are applied in
    uint32_t lane = 0u;   // the lane whose entries and bytes they are
    size_t begin = 0u;
    size_t end = 0u;      // past its last entry
    size_t creates = 0u;  // of them the entities it created, made live by apply_lane_births
    size_t emplaces = 0u; // of them the components it laid
};

/** What the members of one lane kept in a level; its own cache lines, so no lane takes a line from the next one. */
struct alignas(LANE_CACHE_LINE_BYTES) LaneJournal {
    ase::containers::Vector<LaneJournalEntry> entries;
    ase::containers::Vector<LaneJournalSegment> segments;  // the systems whose entries stand here, in their tick order
    ase::containers::Vector<uint8_t> bytes;                // the bytes the emplaces carry (journal.emplace)
    ase::containers::Vector<uint32_t> refused;             // per create refused here, the serial place of its system
    // the birth block of the member that ticks here (P1508): its create entry and its last record in bytes; open while
    // that entry stands in the segment of the ticking member and carries births
    size_t block_at = 0u;
    uint64_t block_last = 0u;
};

/** One entity of a released batch: it left every storage but the entity storage and its mark. */
struct LaneJournalLeft {
    Entity entity = NullEntity;
    Registry::common_type* mark = nullptr;
    size_t share = 0u;  // the position of its system in journal_level
};

/** The apply of one system's journal: in a level by its serial place, over the run by its name. */
struct LaneJournalShare {
    uint32_t place = 0u;
    const char* name = nullptr;
    uint64_t changes = 0u;
    uint64_t emplaces = 0u;  // of the changes, the components laid
    uint64_t gone = 0u;      // the entities it named first for the destroy that asks every storage
    uint64_t left = 0u;      // the entities it named first for the release that asks none (journal_release.hpp)
    int64_t apply_ns = 0;    // the time of its emplaces and removes with their listeners, without the destroys
    // the destroy and the release run once for the level: its part of their time by its part of their entities
    int64_t destroy_ns = 0;
    uint64_t refused = 0u;   // over the run: its creates through the journal that found no place (B4380)
};

/** The free places laid for one creating member before its level; journal.create takes them in order. */
struct LaneBirthSlice {
    size_t next = 0u;      // the position in the entity storage of the next place to hand out
    size_t end = 0u;       // past the last place laid for the member
    uint64_t refused = 0u; // the creates the member made past its places: each answered NullEntity
    size_t first = 0u;     // the position of its first place: next - first are the births it took (B3997)
    // THE PLACES PAST THE SLICE (B4328, F2079): a burst larger than the slice takes every past_step-th place of one row
    // the creators of the level share, from its past_order-th on: first the free places no slice holds, then places
    // the storage does not hold yet. The creators interleave, so no two of them name one place and none depends on
    // which lane ran first; what lies behind the storage is laid by the frame thread at the level end, before the
    // births. Begun behind the storage while free places stood in it, bursts of changing creators crept to the entity
    // mask with few entities living. A creator that also creates outside the journal is the only creator of its level
    // (level_plan.cpp entity_meets) and moves the head of the free places while it ticks: they belong to that head, and
    // its row begins behind the storage at once (B4380). The first tick of a creator takes this row as well (B4101,
    // AC-AVT-KERNEL-0011): its slice is empty, and a slice that grew one place at a time moved every later slice of
    // its level on, so the ids a creator got followed which creator ticked first, and a shuffled run laid the same
    // births on other ids. A step of 0 means a level with no slice
    size_t past_order = 0u;
    size_t past_step = 0u;
    size_t past_head = 0u;    // the position of the first free place no slice holds
    size_t past_room = 0u;    // how many of them stand
    size_t past_behind = 0u;  // the size of the storage when the level began
    uint64_t past = 0u;       // the places it took there
};

/** The position in the entity storage of the n-th place a creator takes past its slice (LaneBirthSlice). */
size_t past_position(const LaneBirthSlice& slice, uint64_t n) {
    const size_t at = slice.past_order + static_cast<size_t>(n) * slice.past_step;
    return at < slice.past_room ? slice.past_head + at : slice.past_behind + (at - slice.past_room);
}

struct ParallelPass;

}  // anonymous namespace

/**
 * WHAT A TICK THAT HOLDS ITS LANE POINTS TO (journal_bulk.hpp, register P1226). LaneJournalPass names the pass: one
 * per pass, laid with the lanes before the first pass. LaneJournalSlice names the birth slice of the member a lane
 * ticks: one per lane, written by that lane alone when its member makes its hold. Both stand in ase::ecs because the
 * header names them; their fields name the types of this file, so no hold casts.
 */
struct LaneJournalPass {
    ParallelPass* pass = nullptr;
};

struct LaneJournalSlice {
    LaneBirthSlice* slice = nullptr;
};

namespace {

/** The lanes and the plans of one App; one per App, in the context of its registry (on the heap of the context). */
struct ParallelPass {
    std::unique_ptr<internal::LevelPool> pool;
    ase::containers::HashMap<uint32_t, const internal::SystemAccessRow*> rows;  // the generated rows by name
    ase::containers::HashMap<int, SchedulePlan> plans;                          // by schedule
    ase::containers::HashSet<uint32_t> present;  // the short names of the storages the registry holds, hashed
    uint64_t present_at = UINT64_MAX;            // the storage count present was read at
    uint64_t present_us = 0u;     // the time refresh_present spent reading the storages, over the run (P1631)
    uint64_t present_reads = 0u;  // how often it read them
    uint64_t plan_us = 0u;        // the time plan_for spent in tick_runs, over the run (P1631)
    uint64_t alone_us = 0u;       // the time of the runs that ticked alone, over the run (P1662)
    uint64_t alone_runs = 0u;     // how many runs ticked alone
    uint64_t alone_top_us = 0u;   // the costliest run that ticked alone since run_schedule last cleared it
    const char* alone_top = nullptr;  // its system
    ase::containers::Vector<ThreadReading> marks;  // per lane: the mark its next slow-run window counts from
    // measured: what handing one level to the lanes costs beyond the time its lanes need for it (lanes_need_us), and
    // the sum of those readings over the run
    uint64_t dispatch_us = 0u;
    uint64_t dispatch_sum_us = 0u;
    // THE LANE OF A THREAD (level_lane.hpp, F2079 point 4): per lane the thread that ticks on it, the serial place of
    // the member it ticks and whether it ticks one now. tick_member writes only the slots of its own lane, around the
    // tick; level_lane finds the calling thread among them, so a library the system calls (ase-hub) keeps its
    // changes for the level end. No thread-local state: the lanes are state of the pass, in the registry's context.
    // Another lane reads the thread and the ticking mark of a lane while it writes them, so both are atomic (relaxed: a
    // lane only asks whether a slot is its own, and its own slot it wrote itself); the place is read by its lane alone.
    std::unique_ptr<std::atomic<pthread_t>[]> lane_threads;
    ase::containers::Vector<uint32_t> lane_places;
    std::unique_ptr<std::atomic<uint8_t>[]> lane_ticking;
    // whether the level that ticks now went to the pool (level_shared, B3998): the scheduler's thread writes it before
    // pool->run and after the join, the lanes only read it while the level runs, so the pool's hand-out orders it
    bool lanes_beside = false;
    uint32_t lane_count = 0u;
    // THE LANE JOURNAL (level_lane.hpp, F2079 6.1a rule 3): per lane the structural changes its members kept, laid with
    // the lanes before the first pass and grown from free memory, never capped; apply_lane_journal empties them after
    // every handed level. The entries stay where their lane laid them, and only the segments of the systems are
    // ordered (B4369): the kernel budget run 1797857366 copied and sorted every entry of the level for that order. The
    // ordered segments, the destroyed entities and their seen set are kept for the next level.
    ase::containers::Vector<LaneJournal> journals;
    // what a tick that holds its lane points to (journal_bulk.hpp, P1226): the pass itself, named once, and per lane
    // the slot of the slice of the member it ticks, laid with the journals
    LaneJournalPass lane_pass;
    ase::containers::Vector<LaneJournalSlice> lane_holds;
    ase::containers::Vector<LaneJournalSegment> journal_segments;
    ase::containers::Vector<Entity> journal_gone;
    ase::containers::HashSet<uint32_t> journal_seen;
    // the released entities of the level that left their storages before (journal_release.hpp), and those of its entities
    // a system of the level laid a component on: both kept for the next level like the lists above
    ase::containers::Vector<LaneJournalLeft> journal_left;
    ase::containers::HashSet<uint32_t> journal_laid;
    // per creating member of the handed level, by its serial place: the free places laid for its journal.create. The
    // map is filled on the frame thread before the level and only read while it runs; each slice is moved on by the
    // one lane that ticks its member
    ase::containers::HashMap<uint32_t, LaneBirthSlice> births;
    uint64_t births_refused = 0u;  // every create refused over the run: past the places laid for its system
    uint64_t journal_entries = 0u;  // every change taken over the run, and the time their applies took
    uint64_t journal_us = 0u;
    // the two parts of the level end that apply nothing (B4369): ordering the segments, and emptying the kept sets
    uint64_t journal_order_ns = 0u;
    uint64_t journal_clear_ns = 0u;
    // of that time the destroys that ask every storage of the registry (their levels, entities and time) and the
    // releases of entities that left their storages before (B4352): what is left are the emplaces and removes
    uint64_t journal_gone_levels = 0u;
    uint64_t journal_gone_entities = 0u;
    uint64_t journal_gone_us = 0u;
    uint64_t journal_left_entities = 0u;
    uint64_t journal_left_us = 0u;
    // WHO PAYS AT THE LEVEL END (B4356, kernel budget run 1797853022: 9729721 changes, 9479163 us, no system named):
    // per system of the applied level its changes and their time, one clock reading per system, and by the hash of
    // the name their sum over the run
    ase::containers::Vector<LaneJournalShare> journal_level;
    ase::containers::HashMap<uint32_t, LaneJournalShare> journal_shares;
    // THE BALANCE OF THE PASS (F2079, kernel budget run 1797551099: one thread carried 100.495 s of 105.50 s own CPU,
    // and the run named no plan line): per reason a run ticked on the frame thread, its runs and its microseconds,
    // and the levels the lanes took; App::shutdown names them once, so a run says why its systems ticked alone.
    uint64_t alone_code_runs = 0u;   // the access row says alone, a cursor slice, or the first tick of the system
    uint64_t alone_code_us = 0u;
    uint64_t alone_ready_runs = 0u;  // a storage its code names was not laid yet: alone, or a first tick kept (B4101)
    uint64_t alone_ready_us = 0u;
    // per system that ticked alone for an unlaid storage, by the hash of its name: its microseconds and its name, so
    // the balance names the systems whose storage stays unlaid (B3956: 179275 runs, 1485513 us, no system named)
    ase::containers::HashMap<uint32_t, uint64_t> unready_us;
    ase::containers::HashMap<uint32_t, const char*> unready_names;
    uint64_t single_runs = 0u;  // the only member of its level
    uint64_t single_us = 0u;
    uint64_t refused_runs = 0u;  // the members of a level the gate kept on the frame thread
    uint64_t refused_us = 0u;
    // per system that ticked on the frame thread as the only member of its level, or that the gate kept there, by the
    // hash of its name: its microseconds, so the balance names the systems that run one after another (B3131, adapter
    // budget run of 2026-12-22 14:50: only member 4424508 us, kept by the gate 1874861 us, no system named)
    ase::containers::HashMap<uint32_t, uint64_t> single_per_us;
    ase::containers::HashMap<uint32_t, uint64_t> refused_per_us;
    ase::containers::HashMap<uint32_t, const char*> kept_names;
    uint64_t handed_levels = 0u;  // the levels the lanes took, their members, their wall time and the members' time
    uint64_t handed_runs = 0u;
    uint64_t handed_us = 0u;
    uint64_t member_us = 0u;
    uint64_t member_cpu_us = 0u;   // the time the worker lane threads stood on a core during their member runs
    uint64_t member_lane_us = 0u;  // the wall time of those worker lane runs
};

/** The functions run after every handed level (on_level_end), in the context of the registry. */
struct LevelEndBook {
    ase::containers::Vector<LevelEnd> ends;
    ase::containers::Vector<void*> contexts;
};

/**
 * THE KEPT TYPES (pass_state.hpp, F2079 6d, ARCH_ASE_SCHEDULE 6.1a rule 2): per type its owner keeps apart, the id of
 * the storage of its new state and the function that lays that state into the type after every run of a schedule.
 * Laid by keep_pass_state in on_start, before the first pass; read only after a run.
 */
struct PassStateBook {
    ase::containers::Vector<uint32_t> storages;
    ase::containers::Vector<PassStateSettle> settles;
    uint32_t laid = 0u;  // how many announced types (announced_pass_states) this registry has laid
};

/**
 * THE ANNOUNCED TYPES (pass_state.hpp, WHY THE TYPE ANNOUNCES ITSELF, P1105 B1): the laying of every type next<T> is
 * written for, filled at the load of each library that writes one, read by the App between runs and never by a lane.
 * It holds code, never state of the world.
 */
ase::containers::Vector<PassStateLay>& announced_pass_states() {
    static ase::containers::Vector<PassStateLay> announced;
    return announced;
}

/**
 * Lays every type announced since the last run of this registry: both storages and its settling, before the run, so
 * no storage is laid in a pass (rule 8) and no system keeps its type by hand (rule 1).
 */
void lay_announced_pass_states(Registry& registry) {
    const auto& announced = announced_pass_states();
    auto* book = registry.ctx().find<PassStateBook>();
    if (announced.empty() || (book != nullptr && book->laid == announced.size())) {
        return;  // nothing announced, or every announced type stands in this registry
    }
    for (uint32_t index = book != nullptr ? book->laid : 0u; index < announced.size(); ++index) {
        announced[index](registry);
    }
    registry.ctx().find<PassStateBook>()->laid = static_cast<uint32_t>(announced.size());
}

/**
 * EVERY STORAGE THE APP NEEDS STANDS BEFORE THE FIRST PASS (F2079 rule 4.10, ARCH_ASE_SCHEDULE 6.1a rule 8,
 * AC-AVT-ECS-0023): the status rows the App keeps per tick and per module, its requests and gates, and both storages of
 * every announced type. Laid lazily, the first tick laid them and every one counted as a storage born in a pass.
 */
void lay_app_storages(Registry& registry) {
    (void)registry.storage<EcsAppStaShtdComponent>();
    (void)registry.storage<EcsAppQuitReqTag>();
    (void)registry.storage<EcsAppStaTickComponent>();
    (void)registry.storage<EcsAppStaNetComponent>();
    (void)registry.storage<EcsAppStaTimComponent>();
    (void)registry.storage<EcsAppReqSchdComponent>();
    (void)registry.storage<EcsAppRgnGateTag>();
    (void)registry.storage<types::RegionRect>();
    (void)registry.storage<EcsAppStaModTimComponent>();
    (void)registry.storage<EcsAppStaModRndComponent>();
    (void)registry.storage<EcsAppStaModPeakComponent>();
    (void)registry.storage<EcsAppStaModEntComponent>();
    lay_announced_pass_states(registry);
}

/** What one settling of the kept types hands its lanes. */
struct PassStateRun {
    Registry* registry = nullptr;
    const PassStateBook* book = nullptr;
};

/** Lays the new state of one kept type into the type; each index is one storage, so no two lanes share a storage. */
void settle_one(void* context, uint32_t index, uint32_t lane) {
    (void)lane;
    const PassStateRun& run = *static_cast<const PassStateRun*>(context);
    run.book->settles[index](*run.registry);
}

/** A settling that stands names its storage while it stands. */
void settle_stall(void* context, uint32_t index, uint32_t lane, uint64_t waited_ms) {
    const PassStateRun& run = *static_cast<const PassStateRun*>(context);
    log::warn(log::WRN::CAT::WORK_PRECLUDED, "App", "pass_state_settle_stall", static_cast<float>(waited_ms),
              static_cast<float>(lane));
    log::info("[App] settling the new state of storage {} stands {} ms on lane {}", run.book->storages[index],
              waited_ms, lane);
}

/**
 * Lays the new state of every kept type into its type after a run of a schedule (rule 2: the readers of the next run
 * read what this run computed). Storage by storage on the lanes of the pass (rule 6: sharded, no single apply
 * thread); the same on one lane and on all, since each storage is settled by one lane from the new state alone.
 */
void settle_pass_states(Registry& registry) {
    const auto* book = registry.ctx().find<PassStateBook>();
    if (book == nullptr || book->settles.empty()) {
        return;
    }
    PassStateRun run{&registry, book};
    auto* pass = registry.ctx().find<ParallelPass>();
    const auto count = static_cast<uint32_t>(book->settles.size());
    if (pass != nullptr && pass->pool && count > 1u) {
        pass->pool->run(count, &settle_one, &settle_stall, &run);
        return;
    }
    for (uint32_t index = 0u; index < count; ++index) {
        settle_one(&run, index, 0u);
    }
}

ParallelPass& parallel_pass(Registry& registry) {
    if (auto* pass = registry.ctx().find<ParallelPass>(); pass != nullptr) {
        return *pass;
    }
    auto& pass = registry.ctx().emplace<ParallelPass>();
    pass.pool = std::make_unique<internal::LevelPool>();
    // THE LANES STAND BEFORE THE FIRST PASS (F2079 rule 4.10, register D3115, AC-AVT-ECS-0019): started inside the
    // first handed level, their creation fell into the wall time of that level, and the first pass of a world never
    // used its cores
    pass.pool->start();
    pass.marks.resize(pass.pool->lanes());
    pass.lane_count = pass.pool->lanes();
    pass.lane_threads = std::make_unique<std::atomic<pthread_t>[]>(pass.lane_count);
    pass.lane_places.assign(pass.lane_count, 0u);
    pass.lane_ticking = std::make_unique<std::atomic<uint8_t>[]>(pass.lane_count);
    for (uint32_t lane = 0u; lane < pass.lane_count; ++lane) {
        pass.lane_ticking[lane].store(0u, std::memory_order_relaxed);
    }
    pass.journals.resize(pass.lane_count);
    pass.lane_holds.resize(pass.lane_count);
    pass.lane_pass.pass = &pass;
    size_t count = 0u;
    const internal::SystemAccessRow* rows = internal::system_access_rows(count);
    pass.rows.reserve(count);
    for (size_t i = 0u; i < count; ++i) {
        pass.rows.emplace(rows[i].name, &rows[i]);
    }
    log::info("[App] parallel pass: {} lanes from the cores the process may use, {} access rows", pass.pool->lanes(),
              count);
    return pass;
}

/**
 * Applies what the members of a handed level kept in the journals of their lanes (level_lane.hpp lane_journal_take),
 * on the scheduler's thread after the level, in the serial order of the systems: the segments apply_lane_births
 * ordered by the serial place of their system are walked one after the other, each in the order its system made its
 * changes. The apply is the same on one lane and on all lanes. An entity no longer valid, or
 * destroyed once already, is passed over; the destroys go in one destroy_held, the same removes and destroy listeners
 * registry::destroy makes. Drops and handovers run before it, each where its system made it. The entities of a released
 * batch (journal_release.hpp) go behind it: each leaves its mark and then the entity storage, and no storage is asked.
 */
void apply_lane_journal(ParallelPass& pass, Registry& registry);

/**
 * Keeps one change on the lane that ticks its member: the entry behind the others of the lane, and its count on the
 * segment of the member, which begins with its first change. The lane writes only its own journal; no other lane
 * touches it while the level runs (laid in parallel_pass). lane counts from 1, as ticking_lane answers it.
 */
void keep_lane_entry(ParallelPass& pass, uint32_t lane, const LaneJournalEntry& entry) {
    LaneJournal& own = pass.journals[lane - 1u];
    const uint32_t place = pass.lane_places[lane - 1u];
    if (own.segments.empty() || own.segments.back().place != place) {
        own.segments.push_back(LaneJournalSegment{place, lane - 1u, own.entries.size(), own.entries.size(), 0u, 0u});
    }
    LaneJournalSegment& segment = own.segments.back();
    ++segment.end;
    segment.creates += entry.kind == LaneJournalKind::Create ? 1u : 0u;
    // a create that carries its first components (P1501) lays them as an emplace does
    segment.emplaces += (entry.kind == LaneJournalKind::Emplace || entry.apply != nullptr) ? 1u : 0u;
    own.entries.push_back(entry);
}

/**
 * Orders the segments of the lanes by the serial place of their system. Each lane takes the members of a level in
 * their order, so its segments stand ordered and an insertion moves few of them; segments of one place keep the order
 * of their lanes.
 */
void order_lane_segments(ParallelPass& pass) {
    auto& segments = pass.journal_segments;
    segments.clear();
    for (const LaneJournal& lane : pass.journals) {
        for (const LaneJournalSegment& segment : lane.segments) {
            segments.push_back(segment);
            for (size_t at = segments.size() - 1u; at > 0u && segments[at - 1u].place > segment.place; --at) {
                segments[at] = segments[at - 1u];
                segments[at - 1u] = segment;
            }
        }
    }
}

/** Empties a set kept for the next level at the cost of what it holds: see LANE_SET_SPARSE_BUCKETS. */
void empty_lane_set(ase::containers::HashSet<uint32_t>& set) {
    if (set.empty()) {
        return;
    }
    if (set.size() * LANE_SET_SPARSE_BUCKETS >= set.bucket_count()) {
        set.clear();
        return;
    }
    for (auto at = set.begin(); at != set.end();) {
        at = set.erase(at);
    }
}

/**
 * Makes one place a create of the handed level took a live entity: it was laid free before the level and handed to
 * exactly one member, so the hinted create takes exactly that place; another one is reported.
 */
void make_lane_place_live(Registry& registry, Entity place) {
    const Entity born = registry.create(place);
    if (born != place) {
        log::error(log::ERR::CAT::INPUT_REJECTED, "App", "lane_birth_place", static_cast<float>(entity_id(born)),
                   static_cast<float>(entity_id(place)));
    }
}

/**
 * Makes every place a journal.create of the handed level took a live entity, in the serial order of the systems and
 * in the order of their calls, every birth of a birth block (P1508) where its create entry stands, with the construct
 * listeners of the entity storage. It runs before the level ends of
 * the libraries, so a hub write the level made on such an entity finds it live. Each place was laid free before the
 * level (lay_free_places) and handed to exactly one member, so the hinted create takes exactly that place. The order
 * of the segments laid here stands for apply_lane_journal of the same level end.
 */
void apply_lane_births(ParallelPass& pass, Registry& registry) {
    const uint64_t order_begun_ns = utils::monotonic_nanos();
    order_lane_segments(pass);
    pass.journal_order_ns += utils::monotonic_nanos() - order_begun_ns;
    for (const LaneJournalSegment& segment : pass.journal_segments) {
        if (segment.creates == 0u) {
            continue;
        }
        const auto& entries = pass.journals[segment.lane].entries;
        for (size_t at = segment.begin; at < segment.end; ++at) {
            if (entries[at].kind != LaneJournalKind::Create) {
                continue;
            }
            if (entries[at].births == 0u) {
                make_lane_place_live(registry, entries[at].entity);
                continue;
            }
            // a birth block (P1508) makes its places live in the order its member took them
            const LaneJournal& own = pass.journals[segment.lane];
            LaneBlockBirth record;
            for (uint64_t next = entries[at].payload, left = entries[at].births; left != 0u; --left) {
                std::memcpy(&record, own.bytes.data() + next, sizeof(LaneBlockBirth));
                make_lane_place_live(registry, record.entity);
                next = record.next;
            }
        }
    }
}

/**
 * Lays the parts of every birth of one birth block (register P1508) where its create entry stands, in the order its
 * member took them, as a create that carries its first components (P1501) lays them; a birth that is not live is
 * passed over, as every entry of an entity no longer valid is.
 */
void lay_lane_block(Registry& registry, const LaneJournal& own, const LaneJournalEntry& entry) {
    LaneBlockBirth record;
    for (uint64_t next = entry.payload, left = entry.births; left != 0u; --left) {
        std::memcpy(&record, own.bytes.data() + next, sizeof(LaneBlockBirth));
        if (record.apply != nullptr && registry.valid(record.entity)) {
            record.apply(registry, record.entity, own.bytes.data() + next + sizeof(LaneBlockBirth));
        }
        next = record.next;
    }
}

void apply_lane_journal(ParallelPass& pass, Registry& registry) {
    pass.journal_level.clear();
    if (pass.journal_segments.empty()) {
        return;
    }
    const uint64_t start_ns = utils::monotonic_nanos();
    pass.journal_gone.clear();
    empty_lane_set(pass.journal_seen);
    pass.journal_clear_ns += utils::monotonic_nanos() - start_ns;
    uint64_t changes = 0u;
    int64_t share_begun_ns = 0;
    for (const LaneJournalSegment& segment : pass.journal_segments) {
        if (pass.journal_level.empty() || pass.journal_level.back().place != segment.place) {
            const int64_t now_ns = utils::monotonic_nanos();
            if (!pass.journal_level.empty()) {
                pass.journal_level.back().apply_ns = now_ns - share_begun_ns;
            }
            share_begun_ns = now_ns;
            LaneJournalShare next;
            next.place = segment.place;
            pass.journal_level.push_back(next);
        }
        LaneJournalShare& share = pass.journal_level.back();
        const size_t kept = segment.end - segment.begin;
        changes += static_cast<uint64_t>(kept);
        share.changes += static_cast<uint64_t>(kept);
        share.emplaces += static_cast<uint64_t>(segment.emplaces);
        // apply_lane_births made them live before the level ends of the libraries; a create that carries its first
        // components (P1501) or a birth block (P1508) counts as an emplace, so its parts are still laid below
        if (segment.creates == kept && segment.emplaces == 0u) {
            continue;
        }
        const LaneJournal& own = pass.journals[segment.lane];
        // the storage the last remove of the segment went to: a system removes one type many times in a row
        uint32_t removed_from = 0u;
        Registry::common_type* removed_pool = nullptr;
        for (size_t at = segment.begin; at < segment.end; ++at) {
            const LaneJournalEntry& entry = own.entries[at];
            if (entry.kind == LaneJournalKind::Holders) {
                // journal.destroy_holders names a storage, not an entity: its holders are read here, after every
                // earlier entry of the same system, so the marks that system laid through the journal in this level
                // are held
                if (auto* pool = registry.storage(entry.storage); pool != nullptr) {
                    for (const Entity holder : *pool) {
                        if (pass.journal_seen.insert(entity_id(holder)).second) {
                            pass.journal_gone.push_back(holder);
                            ++share.gone;
                        }
                    }
                }
                continue;
            }
            if (!registry.valid(entry.entity)) {
                continue;
            }
            if (entry.kind == LaneJournalKind::Drop) {
                drop_components(registry, entry.entity);
            } else if (entry.kind == LaneJournalKind::Remove) {
                if (removed_pool == nullptr || removed_from != entry.storage) {
                    removed_from = entry.storage;
                    removed_pool = registry.storage(entry.storage);
                }
                // the storage's remove fires its destroy listeners, as registry.remove would
                if (removed_pool != nullptr && removed_pool->contains(entry.entity)) {
                    removed_pool->remove(entry.entity);
                }
            } else if (entry.kind == LaneJournalKind::Defer) {
                destroy_defer(registry, &entry.entity, &entry.entity + 1);
            } else if (entry.kind == LaneJournalKind::Emplace) {
                // the storage's emplace_or_replace fires its construct or update listeners, as registry.emplace would
                entry.apply(registry, entry.entity, own.bytes.data() + entry.payload);
            } else if (entry.kind == LaneJournalKind::Create) {
                // apply_lane_births made it live before the level ends of the libraries; a create that carries its
                // first components (P1501) lays them here, where the emplace that followed it stood; a birth block
                // (P1508) lays the parts of all its births here
                if (entry.births != 0u) {
                    lay_lane_block(registry, own, entry);
                } else if (entry.apply != nullptr) {
                    entry.apply(registry, entry.entity, own.bytes.data() + entry.payload);
                }
                continue;
            } else if (pass.journal_seen.insert(entity_id(entry.entity)).second) {
                if (entry.mark != nullptr) {
                    pass.journal_left.push_back(
                        LaneJournalLeft{entry.entity, entry.mark, pass.journal_level.size() - 1u});
                    ++share.left;
                } else {
                    pass.journal_gone.push_back(entry.entity);
                    ++share.gone;
                }
            }
        }
    }
    pass.journal_level.back().apply_ns = utils::monotonic_nanos() - share_begun_ns;
    // A RELEASED ENTITY ASKS NO STORAGE (B4352, AC-AVT-ECS-0007): it left them all but its mark before its release was
    // kept (journal_release.hpp), and destroy_held asked every occupied storage of the registry for the whole batch
    // again, in each pass. One a system of this level laid a component on holds a storage again and goes with the
    // destroys that ask them all.
    if (!pass.journal_left.empty()) {
        const uint64_t laid_begun_ns = utils::monotonic_nanos();
        empty_lane_set(pass.journal_laid);
        pass.journal_clear_ns += utils::monotonic_nanos() - laid_begun_ns;
        for (const LaneJournalSegment& segment : pass.journal_segments) {
            if (segment.emplaces == 0u) {
                continue;
            }
            const auto& entries = pass.journals[segment.lane].entries;
            for (size_t at = segment.begin; at < segment.end; ++at) {
                if ((entries[at].kind == LaneJournalKind::Emplace || entries[at].apply != nullptr) &&
                    pass.journal_seen.find(entity_id(entries[at].entity)) != pass.journal_seen.end()) {
                    pass.journal_laid.insert(entity_id(entries[at].entity));
                }
            }
        }
        size_t kept = 0u;
        for (const LaneJournalLeft& left : pass.journal_left) {
            if (pass.journal_laid.find(entity_id(left.entity)) != pass.journal_laid.end()) {
                pass.journal_gone.push_back(left.entity);
                --pass.journal_level[left.share].left;
                ++pass.journal_level[left.share].gone;
            } else {
                pass.journal_left[kept] = left;
                ++kept;
            }
        }
        pass.journal_left.resize(kept);
    }
    const uint64_t gone_begun_ns = utils::monotonic_nanos();
    destroy_held(registry, pass.journal_gone.begin(), pass.journal_gone.end());
    const uint64_t left_begun_ns = utils::monotonic_nanos();
    if (!pass.journal_left.empty()) {
        auto& entities = registry.storage<Entity>();
        for (const LaneJournalLeft& left : pass.journal_left) {
            if (left.mark->contains(left.entity)) {
                left.mark->remove(left.entity);
            }
            // a destroy listener above may have taken it already
            if (entities.contains(left.entity)) {
                entities.erase(left.entity);
            }
        }
        const uint64_t left_ns = utils::monotonic_nanos() - left_begun_ns;
        for (LaneJournalShare& share : pass.journal_level) {
            share.destroy_ns += static_cast<int64_t>(left_ns * share.left / pass.journal_left.size());
        }
        pass.journal_left_us += static_cast<uint64_t>(left_ns / utils::NANOS_PER_MICRO);
        pass.journal_left_entities += static_cast<uint64_t>(pass.journal_left.size());
        pass.journal_left.clear();
    }
    if (!pass.journal_gone.empty()) {
        // the destroy asks the storages once for the whole batch, so no clock parts it by system: each system is
        // booked the part of its entities (B4357), and the balance ranks a system that only destroys by it
        const uint64_t gone_ns = left_begun_ns - gone_begun_ns;
        for (LaneJournalShare& share : pass.journal_level) {
            share.destroy_ns += static_cast<int64_t>(gone_ns * share.gone / pass.journal_gone.size());
        }
        ++pass.journal_gone_levels;
        pass.journal_gone_entities += static_cast<uint64_t>(pass.journal_gone.size());
        pass.journal_gone_us += static_cast<uint64_t>((left_begun_ns - gone_begun_ns) / utils::NANOS_PER_MICRO);
    }
    for (LaneJournal& lane : pass.journals) {
        lane.entries.clear();
        lane.segments.clear();
        lane.bytes.clear();
    }
    pass.journal_segments.clear();
    pass.journal_entries += changes;
    pass.journal_us += static_cast<uint64_t>((utils::monotonic_nanos() - start_ns) / utils::NANOS_PER_MICRO);
}

/** The storage count of the registry: the distance of its storage range, O(1). */
uint64_t storage_count(Registry& registry) {
    return static_cast<uint64_t>(registry.storage().end() - registry.storage().begin());
}

/**
 * Names the storages laid since the last read once their count changed. The registry appends every new storage
 * behind the older ones and never takes one away, so the names read before stand and only the range from present_at
 * to the new count is read (register P1657: naming every storage anew cost 23904 us in 24 reads of pass 833 of the
 * kernel budget run). The first read, or a count below the one read before, names them all.
 */
void refresh_present(ParallelPass& pass, Registry& registry) {
    const uint64_t count = storage_count(registry);
    if (count == pass.present_at) {
        return;
    }
    const int64_t read_begin_ns = utils::monotonic_nanos();
    const bool whole = pass.present_at == UINT64_MAX || pass.present_at > count;
    if (whole) {
        pass.present.clear();
    }
    auto first = registry.storage().begin();
    first += static_cast<std::ptrdiff_t>(whole ? 0u : pass.present_at);
    for (auto it = first, last = registry.storage().end(); it != last; ++it) {
        auto [id, pool] = *it;
        // a void storage (a hub row kind or mark) is named by its id: the hash of the literal its system hands the
        // hub (gen_system_access.py row_storage), so a system ticks alone until the storage it names exists
        if (pool.type() == entt::type_id<void>()) {
            pass.present.insert(static_cast<uint32_t>(id));
            continue;
        }
        const std::string_view full = pool.type().name();
        const size_t cut = full.rfind("::");
        const std::string_view short_name = cut == std::string_view::npos ? full : full.substr(cut + 2u);
        auto name = static_cast<uint32_t>(entt::hashed_string::value(short_name.data(), short_name.size()));
        /* THE NEW STATE OF T IS NAMED T@next (register B4116, P1105 B1): its storage holds the same type T under the id
         * pass_state.hpp new_state_id gives it, and gen_system_access.py names it T@next. Named by its type alone it
         * never matched that name, so every system writing ecs::next<T> ticked alone with "storage not laid"
         * (SpatialQryTacLvlSystem 3708 us in adapter log 1797654761). FNV-1a has no final step, so the hash of T@next
         * goes on from the hash of T over the bytes of the mark. */
        constexpr uint32_t FNV_PRIME_32 = 16777619u;  // the prime of the 32-bit FNV-1a entt::hashed_string uses
        const auto next_id = static_cast<uint32_t>(pool.type().hash()) ^
                             static_cast<uint32_t>(entt::hashed_string::value("ase.next"));
        if (static_cast<uint32_t>(id) == next_id) {
            for (const char byte : std::string_view{"@next"}) {
                name = (name ^ static_cast<uint8_t>(byte)) * FNV_PRIME_32;
            }
        }
        pass.present.insert(name);
    }
    pass.present_at = count;
    pass.present_us += micros_since(read_begin_ns);
    ++pass.present_reads;
}

/** Whether a name of a storage set is also a hub key or row kind of the same system: then it names a row kind. */
bool names_row_kind(const internal::LevelPlanSets& sets, uint32_t name) {
    for (const auto* run : {&sets.hub_reads, &sets.hub_writes}) {
        for (uint32_t key : *run) {
            if (key == name) {
                return true;
            }
        }
    }
    return false;
}

/**
 * Whether a storage the system only reads (named in its reads, not in its writes, no hub row kind) stands nowhere yet:
 * its own tick never lays it, so keeping it as a member waits for nothing (the mark of the hub lane journal in an App
 * that never laid the journal).
 */
bool misses_read_storage(const ParallelPass& pass, const internal::LevelPlanSets& sets) {
    for (uint32_t name : sets.reads) {
        if (pass.present.find(name) != pass.present.end() || names_row_kind(sets, name)) {
            continue;
        }
        bool written = false;
        for (uint32_t write : sets.writes) {
            written = written || write == name;
        }
        if (!written) {
            return true;
        }
    }
    return false;
}

/**
 * Whether every storage the sets of a system name exists already, so its tick lays none beside another system. A
 * missing storage of a hub row kind (a name of the storage sets that the hub sets name too, gen_system_access.py
 * row_storage and resolve_keys) is laid here, on the calling thread before the level runs side by side (F2079
 * point 5): it is the empty void storage hub::with_row, row_create and row_tag lay on their first use, so laying it
 * earlier changes no set a view visits. A missing component storage needs its type, which only the code of its
 * system names: that system still ticks alone once and lays it there.
 */
bool storages_ready(ParallelPass& pass, Registry& registry, const internal::LevelPlanSets& sets) {
    // the entity storage stands in neither run: level_plan.cpp sets_of takes it out into entity_read, entity_write
    bool laid = false;
    bool ready = true;
    for (const auto* run : {&sets.reads, &sets.writes}) {
        for (uint32_t name : *run) {
            if (pass.present.find(name) != pass.present.end()) {
                continue;
            }
            if (!names_row_kind(sets, name)) {
                ready = false;
                continue;
            }
            (void)registry.storage<void>(name);
            laid = true;
        }
    }
    if (laid) {
        refresh_present(pass, registry);
    }
    return ready;
}

/**
 * Lays free places in the entity storage until at least want stand behind its live ones, and hands back how many
 * stand free. The places are created by the plain entity storage of EnTT 3.13 (basic_storage<Entity>::emplace calls
 * the sparse set's try_emplace by its qualified name), so no construct signal fires and no listener sees them; the
 * head of the free list then moves back to where it stood, and every laid place is free, never handed out. The
 * free places already standing are counted, never walked: only the missing ones are appended.
 */
template <typename LiveStorage>
size_t lay_free_places(LiveStorage& live, size_t want) {
    auto& plain = static_cast<entt::basic_storage<Registry::entity_type>&>(live);
    const size_t head = plain.free_list();
    // NO PLACE PAST THE ENTITY MASK (B4002, AC-AVT-ECS-0020 drawn at 43 systems): EnTT aborts in entity_at once a
    // place reaches the mask, so laying stops below it; a create without a laid place is refused (NullEntity) and
    // what stands stays untouched, never a crash at the mask
    const auto ceiling = static_cast<size_t>(entt::entt_traits<Registry::entity_type>::entity_mask);
    // ONLY THE MISSING PLACES ARE APPENDED (register D3118, AC-AVT-ECS-0020): emplace() hands out the free place at
    // the head before it appends, so a loop from head walked every place that already stood free once per call, and
    // the grown create of a first creator called it once per create: draws of 29 to 34 systems took 43 to 94 s per
    // App, and the 300 s deadline cut the run. The head stands at the end while the loop appends, so every emplace
    // appends; the standing free places already count in size() - head.
    if (plain.size() - head < want) {
        plain.free_list(plain.size());
        while (plain.size() - head < want && plain.size() < ceiling) {
            plain.emplace();  // no free place stands behind the head, so it appends one at the end of the storage
        }
    }
    plain.free_list(head);
    return plain.size() - head;
}

/** The names of the systems of a schedule in their order, as one key: the plan is built anew once it changes. */
uint64_t schedule_key(const ase::containers::Vector<std::unique_ptr<System>>& systems) {
    constexpr uint64_t FNV64_OFFSET = 14695981039346656037ull;
    constexpr uint64_t FNV64_PRIME = 1099511628211ull;
    uint64_t key = FNV64_OFFSET;
    for (const auto& system : systems) {
        const uint64_t name = system ? static_cast<uint64_t>(entt::hashed_string::value(system->name())) : 0u;
        key = (key ^ name) * FNV64_PRIME;
    }
    return (key ^ static_cast<uint64_t>(systems.size())) * FNV64_PRIME;
}

/** The levels of a schedule run, one batch at a time, handed to the lanes. */
struct LevelBatch {
    Registry* registry = nullptr;
    SystemRun* runs = nullptr;
    const uint32_t* members = nullptr;  // the places in runs of the members of this batch
    ThreadReading* marks = nullptr;     // per lane
    ParallelPass* pass = nullptr;       // its lane slots (lane_threads, lane_places, lane_ticking)
    int64_t start_ns = 0;              // a lane whose mark is older reads a new one before its first tick
    Schedule schedule = Schedule::Initialization;  // named by a stall report
    uint32_t level = 0u;                           // named by a stall report
};

/**
 * Names the system a lane still ticks while its level stands (internal::LevelStall): one line per standing member at
 * one, two, four and more seconds, so a tick blocked on a lock or a wait carries its name into the log.
 */
void stall_member(void* context, uint32_t index, uint32_t lane, uint64_t waited_ms) {
    const LevelBatch& batch = *static_cast<const LevelBatch*>(context);
    const SystemRun& run = batch.runs[batch.members[index]];
    log::warn(log::WRN::CAT::WORK_PRECLUDED, "App", "parallel_level_stall", static_cast<float>(waited_ms),
              static_cast<float>(lane));
    log::info("[App] parallel level {} of {} stands {} ms: lane {} still ticks {}", batch.level,
              schedule_name(batch.schedule), waited_ms, lane, run.system->name());
}

/** Ticks one member of a batch on its lane and measures it; it touches nothing but its own run and its lane's mark. */
void tick_member(void* context, uint32_t index, uint32_t lane) {
    LevelBatch& batch = *static_cast<LevelBatch*>(context);
    SystemRun& run = batch.runs[batch.members[index]];
    ThreadReading& mark = batch.marks[lane];
    if (mark.wall_ns < batch.start_ns) {
        mark = thread_reading();
    }
    batch.pass->lane_threads[lane].store(pthread_self(), std::memory_order_relaxed);
    batch.pass->lane_places[lane] = run.index;
    batch.pass->lane_ticking[lane].store(1u, std::memory_order_relaxed);
    /* ONLY A WORKER LANE READS ITS CLOCK (register P1233, AC-AVT-ADP-GODOT-0004): the thread clock is a system call,
     * and read around every member run it cost the short runs of the frame thread about a third more in the adapter
     * budget run of 02:23 (kept by gate 3.75 to 5.41 us a run). The question it answers is whether a worker lane had
     * its core, so the frame thread, lane 0, never asks it. */
    const bool worker = lane != 0u;
    const int64_t begin = utils::monotonic_nanos();
    const uint64_t cpu_begin = worker ? thread_cpu_us() : 0u;
    run.system->tick(*batch.registry, run.dt);
    run.us = static_cast<uint64_t>((utils::monotonic_nanos() - begin) / utils::NANOS_PER_MICRO);
    const uint64_t cpu_end = worker ? thread_cpu_us() : 0u;
    run.cpu_us = cpu_end > cpu_begin ? cpu_end - cpu_begin : 0u;
    run.cpu_wall_us = worker ? run.us : 0u;
    batch.pass->lane_ticking[lane].store(0u, std::memory_order_relaxed);
    run.slow = run.us > SYSTEM_WAIT_NAMED_US;
    if (run.slow) {
        const ThreadReading now = thread_reading();
        run.window.wall_ns = now.wall_ns > mark.wall_ns ? now.wall_ns - mark.wall_ns : 0;
        run.window.cpu_us = now.cpu_us > mark.cpu_us ? now.cpu_us - mark.cpu_us : 0u;
        run.window.vcsw = now.vcsw > mark.vcsw ? now.vcsw - mark.vcsw : 0u;
        run.window.ivcsw = now.ivcsw > mark.ivcsw ? now.ivcsw - mark.ivcsw : 0u;
        run.window.faults = now.faults > mark.faults ? now.faults - mark.faults : 0u;
        run.window.majflt = now.majflt > mark.majflt ? now.majflt - mark.majflt : 0u;
        mark = now;
    }
}

/**
 * Ticks one run on the calling thread while no other system ticks, inside the brackets of the serial loop: its slice
 * cursor right before it, the storages it lays (B2796) and the live entities it adds or takes (P1) read around it,
 * outside its time bracket.
 */
template <typename LiveStorage>  // the entity storage, as registry.storage<Registry::entity_type>() hands it out
void tick_alone(Registry& registry, LiveStorage& live, SystemRun& run, ThreadReading& mark) {
    if (run.cursor) {
        registry.ctx().insert_or_assign(SystemSliceCursor{run.cursor_slice, run.cursor_slices});
    }
    const uint64_t pools_begin = storage_count(registry);
    const size_t live_begin = live.free_list();
    const int64_t begin = utils::monotonic_nanos();
    run.system->tick(registry, run.dt);
    run.us = static_cast<uint64_t>((utils::monotonic_nanos() - begin) / utils::NANOS_PER_MICRO);
    const size_t live_end = live.free_list();
    const uint64_t pools_end = storage_count(registry);
    run.pools = pools_end > pools_begin ? pools_end - pools_begin : 0u;
    // A STORAGE IS LAID ONCE (B2796): the registry appends a new storage behind every older one, so the storages
    // from pools_begin on are the ones this tick laid. One line per laying tick names the system, its count and
    // the first and last component it laid: the system a module may let lay them in its on_start instead of its
    // first measured tick. A line per storage stood 6629 times in one adapter run and held the host step of the
    // boot (AC-AVT-ADP-GODOT-0010, 07:37:19).
    if (run.pools > 0u) {
        const auto laid_first = registry.storage().begin() + static_cast<std::ptrdiff_t>(pools_begin);
        const auto laid_last = registry.storage().begin() + static_cast<std::ptrdiff_t>(pools_end - 1u);
        log::info("[App] {} storages laid by {}: {} to {}", run.pools, run.system->name(),
                  laid_first->second.type().name(), laid_last->second.type().name());
    }
    run.born = live_end > live_begin ? static_cast<uint64_t>(live_end - live_begin) : 0u;
    run.gone = live_begin > live_end ? static_cast<uint64_t>(live_begin - live_end) : 0u;
    // the thread reading of a slow run: its window since the mark, then the mark moves here
    run.slow = run.us > SYSTEM_WAIT_NAMED_US;
    if (run.slow) {
        const ThreadReading now = thread_reading();
        run.window.wall_ns = now.wall_ns > mark.wall_ns ? now.wall_ns - mark.wall_ns : 0;
        run.window.cpu_us = now.cpu_us > mark.cpu_us ? now.cpu_us - mark.cpu_us : 0u;
        run.window.vcsw = now.vcsw > mark.vcsw ? now.vcsw - mark.vcsw : 0u;
        run.window.ivcsw = now.ivcsw > mark.ivcsw ? now.ivcsw - mark.ivcsw : 0u;
        run.window.faults = now.faults > mark.faults ? now.faults - mark.faults : 0u;
        run.window.majflt = now.majflt > mark.majflt ? now.majflt - mark.majflt : 0u;
        mark = now;
    }
}

/**
 * THE SYSTEM OBJECTS THE APP REGISTERED (F2079, AC-AVT-PHYSICS-0065, SIGABRT in core 3477791), in the registry
 * context: each object App::finalize_system handed to the registry, with the hash of its name(). A row is read from
 * the code of the class registered under that name; an object set into the schedule afterwards that hands on the same
 * name (KineticProbe of the physics acceptance wraps every Kinetic system and writes its own tape) ticks code no row
 * describes, so it gets no row and ticks alone.
 */
struct RegisteredSystems {
    ase::containers::HashMap<const System*, uint32_t> names;
};

/** Whether `system` is the object the App registered under the name hashed to `name`. */
bool registered_as(const RegisteredSystems* registered, const System* system, uint32_t name) {
    if (registered == nullptr) return false;
    const auto found = registered->names.find(system);
    return found != registered->names.end() && found->second == name;
}

/** The levels of a schedule; built anew only when its systems or their order changed. */
SchedulePlan& plan_for(ParallelPass& parallel, Schedule schedule,
                       const ase::containers::Vector<std::unique_ptr<System>>& systems,
                       const ase::containers::Vector<size_t>* indices,
                       const ase::containers::Vector<internal::SystemInfo>& infos,
                       const RunConditionTable* conditions, const RegisteredSystems* registered) {
    constexpr uint64_t FNV64_PRIME = 1099511628211ull;
    const uint64_t bound = conditions != nullptr ? static_cast<uint64_t>(conditions->entries.size()) : 0u;
    const uint64_t key = (schedule_key(systems) ^ bound) * FNV64_PRIME;  // a new run_if builds the plan anew
    SchedulePlan& plan = parallel.plans[static_cast<int>(schedule)];
    if (plan.key == key && plan.plan.systems == systems.size()) {
        return plan;
    }
    const size_t count = systems.size();
    ase::containers::Vector<internal::LevelPlanInput> inputs(count);
    for (size_t k = 0u; k < count; ++k) {
        if (!systems[k]) {
            continue;  // no system, no row: it stands alone in the plan and is never chosen
        }
        inputs[k].name = static_cast<uint32_t>(entt::hashed_string::value(systems[k]->name()));
        const auto row = parallel.rows.find(inputs[k].name);
        const bool own = registered_as(registered, systems[k].get(), inputs[k].name);
        inputs[k].row = row != parallel.rows.end() && own ? row->second : nullptr;
        if (row != parallel.rows.end() && !own) {
            log::info("[App] {} ticks alone in {}: the object in the schedule is not the {} the App registered under "
                      "that name, and its row describes only that class",
                      systems[k]->name(), schedule_name(schedule), row->second->type);
        }
        if (conditions != nullptr) {
            for (const RunConditionEntry& entry : conditions->entries) {
                inputs[k].conditioned = inputs[k].conditioned || entry.system_hash == inputs[k].name;
            }
        }
        // every edge goes to the plan; build_level_plan drops the edges of a converted unit (ARCH_ASE_SCHEDULE 6.1a
        // rule 11, P1105 B2)
        if (indices != nullptr && k < indices->size()) {
            for (const std::string& after : infos[(*indices)[k]].run_after) {
                inputs[k].after.push_back(static_cast<uint32_t>(entt::hashed_string::value(after.c_str())));
            }
        }
    }
    plan.plan = internal::build_level_plan(inputs, internal::system_access_pool());
    plan.key = key;
    plan.ticked.assign(count, 0u);
    plan.ready.assign(count, 0u);
    plan.asked_at.assign(count, UINT64_MAX);
    plan.last_us.assign(count, 0u);
    plan.born_most.assign(count, 0u);
    plan.head_most.assign(plan.plan.levels, 0u);
    plan.live_moved.assign(count, 0u);
    plan.live_moves.assign(count, 0u);
    size_t alone = 0u;
    size_t unlisted = 0u;
    for (size_t k = 0u; k < count; ++k) {
        alone += plan.plan.sets[k].alone ? 1u : 0u;
        unlisted += inputs[k].row == nullptr ? 1u : 0u;
    }
    log::info("[App] parallel plan {}: {} systems in {} levels on {} lanes, {} alone by their code, {} without a row",
              schedule_name(schedule), count, plan.plan.levels, parallel.pool->lanes(), alone, unlisted);
    return plan;
}

/** Books a run that ticked alone into the pass: its time, its count and the costliest of the schedule run (P1662). */
void note_alone(ParallelPass& pass, const SystemRun& run) {
    pass.alone_us += run.us;
    ++pass.alone_runs;
    if (run.us > pass.alone_top_us) {
        pass.alone_top_us = run.us;
        pass.alone_top = run.system->name();
    }
}

/**
 * Ticks the chosen runs of a schedule. One lane: every run alone, in serial order. More lanes: level by level; in a
 * level first, one after the other on the calling thread, every run that must not tick beside another (a sliced
 * system and its cursor, a system whose sets name a storage the registry does not hold yet: the storages a level
 * needs are laid before it runs side by side, never while it does), then the rest on the lanes. A level that holds
 * the first tick of a creator stays on the calling thread and ends like a handed one.
 */
template <typename LiveStorage>  // the entity storage, as registry.storage<Registry::entity_type>() hands it out
void tick_runs(Registry& registry, LiveStorage& live, ParallelPass& parallel,
               Schedule schedule, const ase::containers::Vector<std::unique_ptr<System>>& systems,
               const ase::containers::Vector<size_t>* indices,
               const ase::containers::Vector<internal::SystemInfo>& infos, ase::containers::Vector<SystemRun>& runs) {
    ThreadReading& main_mark = parallel.marks[0];
    main_mark = thread_reading();  // the serial loop read its mark at the start of every run
    // A RUN SHUFFLE (run_shuffle.hpp, ARCH_ASE_SCHEDULE 6.1a migration 3, F2122) orders the runs inside every level by
    // its seed; one lane then walks the same levels, so one lane and every lane tick one permutation for one seed
    const RunShuffleSeed* shuffle = registry.ctx().find<RunShuffleSeed>();
    // ONE LANE WALKS THE SAME LEVELS (B4117, B3, AC-AVT-KERNEL-0011): ticked alone, a create of one lane took the free
    // list in run order and its journal changed the registry at once, while every lane took the birth slice of its
    // place and applied at the level end; the same values then stood on other ids. One lane keeps every level here.
    const bool one_lane = parallel.pool->lanes() <= 1u;
    if (runs.size() <= 1u) {
        for (SystemRun& run : runs) {
            tick_alone(registry, live, run, main_mark);
            note_alone(parallel, run);
        }
        return;
    }
    const int64_t plan_begin_ns = utils::monotonic_nanos();
    SchedulePlan& plan = plan_for(parallel, schedule, systems, indices, infos, registry.ctx().find<RunConditionTable>(),
                                  registry.ctx().find<RegisteredSystems>());
    parallel.plan_us += micros_since(plan_begin_ns);
    refresh_present(parallel, registry);
    const uint32_t levels = plan.plan.levels;
    ase::containers::Vector<uint32_t> first(levels + 1u, 0u);
    for (const SystemRun& run : runs) {
        ++first[plan.plan.level_of[run.index] + 1u];
    }
    for (uint32_t l = 0u; l < levels; ++l) {
        first[l + 1u] += first[l];
    }
    ase::containers::Vector<uint32_t> by_level(runs.size(), 0u);
    ase::containers::Vector<uint32_t> fill(first.begin(), first.end() - 1);
    for (uint32_t p = 0u; p < static_cast<uint32_t>(runs.size()); ++p) {
        by_level[fill[plan.plan.level_of[runs[p].index]]++] = p;
    }
    if (shuffle != nullptr) {
        const uint64_t seed = shuffle->seed;
        for (uint32_t l = 0u; l < levels; ++l) {
            std::sort(by_level.begin() + first[l], by_level.begin() + first[l + 1u],
                      [&runs, seed](uint32_t a, uint32_t b) {
                          const uint64_t key_a = run_shuffle_key(
                              seed, static_cast<uint32_t>(entt::hashed_string::value(runs[a].system->name())));
                          const uint64_t key_b = run_shuffle_key(
                              seed, static_cast<uint32_t>(entt::hashed_string::value(runs[b].system->name())));
                          return key_a != key_b ? key_a < key_b : a < b;
                      });
        }
    }
    ase::containers::Vector<uint32_t> members;
    members.reserve(runs.size());
    // THE PLACES FOLLOW THE PLAN, NEVER THE SHUFFLE (B4101, B3, AC-AVT-KERNEL-0011 run 1797903966: 12 storages differed
    // by order alone): the birth slices and past_order were handed in the shuffled member order, so one seed laid the
    // same births on other ids. The members of a level in their run position hand them out; the shuffle orders ticks.
    ase::containers::Vector<uint32_t> placed;
    placed.reserve(runs.size());
    // the first ticks of members whose storage was not laid yet, counted after the level (alone_ready_runs, unready_us)
    ase::containers::Vector<uint32_t> unready_first;
    unready_first.reserve(runs.size());
    // the largest gain a level of this call was kept from, and whether any level went out (the probe at the end)
    uint64_t best_kept_us = 0u;
    bool handed_any = false;
    for (uint32_t l = 0u; l < levels; ++l) {
        members.clear();
        bool first_creator = false;  // a member ticks the first run of a creator: the level stays on this thread
        unready_first.clear();
        for (uint32_t at = first[l]; at < first[l + 1u]; ++at) {
            SystemRun& run = runs[by_level[at]];
            const uint32_t k = run.index;
            // THE FIRST TICK OF A CREATOR GOES THROUGH THE LEVEL END (F2079 rule 3, registers D3115 and B3994,
            // AC-AVT-ECS-0019 and AC-AVT-ECS-0020): the laid places of its journal.create follow the most one of its
            // ticks created (born_most), which only a run measures. Ticked alone, its journal changed the registry at
            // once and the system saw its own change in the first pass (0020: 64 at pass 0). It stays a member: its
            // level is kept on this thread, and its creates take the row past the slices (take_lane_birth, B4101)
            const bool first_create = plan.ticked[k] == 0u && plan.plan.sets[k].creates;
            first_creator = first_creator || first_create;
            const bool by_code = run.cursor || plan.plan.sets[k].alone;
            if (!by_code && plan.ready[k] == 0u && plan.asked_at[k] != parallel.present_at) {
                plan.ready[k] = storages_ready(parallel, registry, plan.plan.sets[k]) ? 1u : 0u;
                plan.asked_at[k] = parallel.present_at;
            }
            // THE FIRST TICK OF A MEMBER WHOSE STORAGE IS NOT LAID YET STAYS A MEMBER (B4101, AC-AVT-KERNEL-0011):
            // ticked alone it ticked in the shuffled order of its level and its journal created at once at the head of
            // the free list, so one seed laid the births of pass 0 on other ids (12 storages of ase-render-data and
            // ase-bdi differed by order alone). A member that never ticked keeps its level on this thread
            // (member_unmeasured): the storage is laid beside no lane and its creates take the places of the plan.
            // One that ticked and still names a missing storage ticks alone as before: kept as a member it would hold
            // its level on this thread in every pass (budget run: 144191 such runs), a serial fallback (F2079 7)
            // A FIRST TICK THAT MISSES A STORAGE IT ONLY READS TICKS ALONE (B4486, AC-AVT-GENETICS-0007): nobody of
            // this App lays such a storage, and the mark of the hub lane journal is one (api.cpp lane journal, every
            // hub writer reads it): kept as a member on lane 1, the hub refused its write while its journal cleared
            // the mark that asked for it, so the genome of every vein was published nowhere
            const bool unready = !by_code && plan.ready[k] == 0u;
            const bool misses_read =
                unready && plan.ticked[k] == 0u && misses_read_storage(parallel, plan.plan.sets[k]);
            if (!by_code && !(unready && (plan.ticked[k] != 0u || misses_read))) {
                if (unready) {
                    unready_first.push_back(by_level[at]);
                }
                members.push_back(by_level[at]);
                continue;
            }
            tick_alone(registry, live, run, main_mark);
            note_alone(parallel, run);
            plan.ticked[k] = 1u;
            plan.last_us[k] = run.us;
            plan.born_most[k] = run.born > plan.born_most[k] ? run.born : plan.born_most[k];
            if (by_code) {
                ++parallel.alone_code_runs;
                parallel.alone_code_us += run.us;
            } else {
                ++parallel.alone_ready_runs;
                parallel.alone_ready_us += run.us;
                const char* unready_name = run.system->name();
                const uint32_t unready_id = entt::hashed_string::value(unready_name);
                parallel.unready_us[unready_id] += run.us;
                parallel.unready_names[unready_id] = unready_name;
            }
            refresh_present(parallel, registry);
        }
        if (members.empty()) {
            continue;
        }
        // A LEVEL GOES TO THE LANES ONLY WHERE IT PAYS (F2079, ECS-0007 777 of 840 at 19:21): the plans hold about
        // one and a third systems per level, and every handed level costs the wake of the lanes and the wait for
        // the last of them. Measured, never assumed: the time the members took at their last tick, without the time
        // the lanes need for them (lanes_need_us), is what the lanes save, and it must exceed what handing a level
        // out cost beyond that need, as the lanes measured it. Until a level was handed once, that cost stands at 0
        // and every level goes out, so the first passes measure it. Both sides count the same need (B4354): weighed
        // against the longest member alone, a level of eight equal members on four lanes counted the half of its work
        // the lanes still do as a gain here and as a cost of handing out in the reading below.
        // THE FIRST TICK OF A MEMBER STAYS ON THIS THREAD (F2079 point 4.10, register B4292): a member that never
        // ticked since the plan was built may lay a storage the access table does not name, and laid on a lane it
        // lands beside the lookups of the other lanes, so every member of its level ticks alone from then on (adapter
        // run 1797832284: Coordination level 123 laid storage 719287609 beside each other and its three Heritage
        // systems ticked alone, the workshop of the start birch got 177 fewer hub values and grew no organ). Kept here,
        // the level lays its storages beside no lane and its pass measures the member; the next pass weighs it.
        uint64_t member_sum_us = 0u;
        uint64_t member_max_us = 0u;
        bool member_unmeasured = false;
        for (uint32_t member : members) {
            const uint32_t member_index = runs[member].index;
            const uint64_t last = plan.last_us[member_index];
            member_sum_us += last;
            member_max_us = last > member_max_us ? last : member_max_us;
            // ONLY A FIRST TICK WITH AN UNLAID STORAGE HOLDS THE LEVEL (F2079 7, AC-AVT-ECS-0019): a member whose named
            // storages all stand lays none on a lane, so its first tick goes out with the level. Held for every first
            // tick, pass 1 of 64 equal systems on four lanes ran serial (ecs budget run 01:16: least sample 0.249332)
            member_unmeasured =
                member_unmeasured || (plan.ticked[member_index] == 0u && plan.ready[member_index] == 0u);
        }
        const uint64_t saved_us =
            member_sum_us - lanes_need_us(member_sum_us, member_max_us, members.size(), parallel.lane_count);
        const bool pays = !one_lane && !first_creator && !member_unmeasured && members.size() > 1u &&
                          (parallel.dispatch_us == 0u || saved_us > parallel.dispatch_us);
        // A LEVEL KEPT ON THIS THREAD TICKS AS A HANDED ONE (F2079 rule 1, register D3114, AC-AVT-PHYSICS-0064):
        // whether a level pays follows the measured times of its members, so the same start goes out on one host frame length
        // and stays here on another. Ticked alone, a member's journal changed the registry at once; handed, at the
        // level end: two runs of the same start parted (hook run 1797585081: 0064 sample 0.00118147 at sample 57).
        // Kept here, its members tick one after another on lane 0, the lane of this thread in a handed level, with
        // the same laid places and the same level end, so the outcome no longer follows the clock.
        if (!pays && members.size() > 1u && saved_us > best_kept_us) {
            best_kept_us = saved_us;
        }
        // THE FREE PLACES A CREATOR TAKES ARE LAID BEFORE THE LEVEL (F2079 point 5, F2089): a creator shares its
        // level with the readers of the entity storage (level_plan.cpp entity_meets), so its create must recycle a
        // free place and never grow the packed array or a sparse page their valid() reads. Twice the most one of
        // its ticks created stands free; the places are laid by the plain storage, without the construct signal,
        // and handed back to the free list at once.
        // THE PLACES OF journal.create (journal.hpp): every creating member gets its own slice of the laid places, in
        // member order, so which place a create takes never depends on the lanes; the slices together are laid.
        // THE ROOM BELOW THE MASK IS SHARED BY DEMAND (ARCH_ASE_HUB section 2a, AC-AVT-ECS-0020 drawn at 54 creators of
        // 7390 births): lay_free_places stops at the entity mask, so slices laid twice their births in member order
        // left the last creators less than one birth each while the room held one for every creator. Where twice
        // the births of the level outgrow the room, every creator gets its births and its share of what remains by
        // its births; where even the births outgrow it, each gets the room in proportion to its births.
        const auto mask = static_cast<uint64_t>(entt::entt_traits<Registry::entity_type>::entity_mask);
        const auto live_count = static_cast<uint64_t>(live.free_list());
        const uint64_t room = mask > live_count ? mask - live_count : 0u;
        placed.assign(members.begin(), members.end());
        std::sort(placed.begin(), placed.end());
        uint64_t born_level = 0u;
        for (uint32_t member : placed) {
            born_level += plan.plan.sets[runs[member].index].creates ? plan.born_most[runs[member].index] : 0u;
        }
        const bool scarce = LAID_FREE_PER_BORN * born_level > room;
        size_t laid_free = live.size() - live.free_list();
        size_t laid_want = 0u;
        parallel.births.clear();
        for (uint32_t member : placed) {
            if (!plan.plan.sets[runs[member].index].creates) {
                continue;
            }
            const uint64_t born = plan.born_most[runs[member].index];
            const uint64_t share = !scarce ? LAID_FREE_PER_BORN * born
                                   : born_level <= room ? born + born * (room - born_level) / born_level
                                                        : born * room / born_level;
            const size_t want = static_cast<size_t>(share);
            const size_t begin = static_cast<size_t>(live.free_list()) + laid_want;
            LaneBirthSlice slice;
            slice.next = begin;
            slice.end = begin + want;
            slice.first = begin;
            parallel.births[runs[member].index] = slice;
            laid_want += want;
        }
        // THE SLICES STAND BEHIND A FRONT ROOM (F2079, AC-AVT-ADP-GODOT-0015, godot draft run of 2026-12-20 00:03): a
        // create outside the journal on a lane (hub::row_create) takes the free place at the head of the free list,
        // and the slices began there, so HydroHubChnkRstrSystem was handed the place its own hub row had just taken:
        // its order was born on that row, ase-hub released the row with the order on it, and 121 returning chunks
        // waited for an answer that never came while ase-hydro held its first load open. The slices move behind a room
        // as large as they are, so the creates at the head walk into that room and never into a slice.
        // THE FRONT ROOM FOLLOWS THE CREATES AT THE HEAD (S0222, godot run 1797737921: 2 orders of HydroHubChnkRstrSystem
        // born off their places at 00:38:47.634): a burst of hub::row_create larger than the slices walked through the
        // room into the places journal.create had handed out, apply_lane_births found them live and the orders were
        // born elsewhere. The room holds twice the most places those creates took in a pass of this level (head_most),
        // and never less than the slices; where the room below the mask is scarce, the head room stands only where
        // the slices still fit behind it
        // THE FRONT ROOM COUNTS IN THE ROOM BELOW THE MASK (register B3988, AC-AVT-SDK-0002 sdk hook run 1797773078:
        // 48 creators of 6420 births each, slices of 616320 and a front room as large, so slices and room outgrew the
        // 740 thousand places below the mask though the slices alone fit, and 38 of 48 creators were handed places
        // lay_free_places never laid). The front room takes only what stands below the mask behind the slices.
        // A DIRECT CREATOR KEEPS THE DISTANCE FROM ITS FIRST BURST ON (register B4380, app run 1797859140): head_most is
        // 0 until a burst was measured, so the slice of HydroHubStrmRgstSystem began at the head itself, its probe
        // entity took the first place of the slice, and both ground orders of the brook were refused
        uint64_t head_room = LAID_FREE_PER_BORN * plan.head_most[l];
        for (uint32_t member : members) {
            const auto& sets = plan.plan.sets[runs[member].index];
            if (sets.creates && sets.entity_write && head_room < DIRECT_FRONT_PLACES) {
                head_room = DIRECT_FRONT_PLACES;
            }
        }
        const uint64_t front_want = !scarce ? (laid_want > head_room ? static_cast<uint64_t>(laid_want) : head_room)
                                            : head_room;
        const uint64_t behind = room > static_cast<uint64_t>(laid_want) ? room - static_cast<uint64_t>(laid_want) : 0u;
        const size_t front = static_cast<size_t>(front_want <= behind ? front_want : (!scarce ? behind : 0u));
        if (front > 0u) {
            for (auto& [index, slice] : parallel.births) {
                (void)index;
                slice.next += front;
                slice.end += front;
                slice.first += front;
            }
        }
        laid_want += front;
        if (laid_free < laid_want) {
            laid_free = lay_free_places(live, laid_want);
        }
        // THE SLICES STAND AT THE TAIL OF THE FREE PLACES (F2079, godot fast run 1797743609: 8 lane_birth_place, ase-hydro
        // held its preload): the front room follows head_most, which grows only after a pass whose burst of
        // hub::row_create was larger, so the first larger burst still walked into handed places. The creates at the
        // head take the free places in their order from the head on; every free place that already stands lies
        // between the head and the slices once they stand at the tail, so a head create meets a slice only after it
        // took every free place before it. No place is laid for it: the free places already stand.
        const size_t free_after = live.size() - live.free_list();
        const size_t tail = free_after > laid_want ? free_after - laid_want : 0u;
        if (tail > 0u) {
            for (auto& [index, slice] : parallel.births) {
                (void)index;
                slice.next += tail;
                slice.end += tail;
                slice.first += tail;
            }
        }
        // THE PLACES PAST THE SLICES (B4328, LaneBirthSlice): the free places before the first slice, then the ones
        // behind the storage, interleaved in plan order for every level, the one with the first tick of a creator too
        // (B4101): a place of a creator follows its position and its own count, never the creates of another
        const size_t past_head = live.free_list();
        size_t slices_begin = live.size();
        for (const auto& [index, slice] : parallel.births) {
            (void)index;
            slices_begin = slice.first < slices_begin ? slice.first : slices_begin;
        }
        // ONE ROOM FOR EVERY CREATOR (B4101, AC-AVT-KERNEL-0011): the free places before the slices stand for the
        // journal-only creators; a creator that also creates at the head takes no place there, so its first position
        // starts at its first turn past the room. With a room of 0 for it, its turn past_behind + at met the turn
        // past_behind + at - room of a journal-only creator, and two creates named one place
        const size_t past_room = slices_begin > past_head ? slices_begin - past_head : 0u;
        const size_t past_step = parallel.births.size();
        size_t past_order = 0u;
        for (uint32_t member : placed) {
            const auto slice = parallel.births.find(runs[member].index);
            if (slice == parallel.births.end()) {
                continue;
            }
            const bool journal_only = !plan.plan.sets[runs[member].index].entity_write;
            const size_t skipped = journal_only || past_order >= past_room
                                       ? 0u
                                       : (past_room - past_order + past_step - 1u) / past_step * past_step;
            slice->second.past_order = past_order + skipped;
            slice->second.past_head = past_head;
            slice->second.past_room = past_room;
            slice->second.past_behind = live.size();
            slice->second.past_step = past_step;
            ++past_order;
        }
        const uint64_t pools_begin = storage_count(registry);
        const size_t live_begin = live.free_list();
        const size_t places_begin = live.size();  // every place laid for the level stands; growth past it is a create
        LevelBatch batch;
        batch.registry = &registry;
        batch.runs = runs.data();
        batch.members = members.data();
        batch.marks = parallel.marks.data();
        batch.pass = &parallel;
        batch.start_ns = utils::monotonic_nanos();
        batch.schedule = schedule;
        batch.level = l;
        if (pays) {
            parallel.lanes_beside = true;
            parallel.pool->run(static_cast<uint32_t>(members.size()), &tick_member, &stall_member, &batch);
            parallel.lanes_beside = false;
        } else {
            for (uint32_t index = 0u; index < static_cast<uint32_t>(members.size()); ++index) {
                tick_member(&batch, index, 0u);
                SystemRun& kept = runs[members[index]];
                const char* kept_name = kept.system->name();
                const uint32_t kept_id = entt::hashed_string::value(kept_name);
                parallel.kept_names[kept_id] = kept_name;
                if (members.size() == 1u) {
                    ++parallel.single_runs;
                    parallel.single_us += kept.us;
                    parallel.single_per_us[kept_id] += kept.us;
                } else {
                    ++parallel.refused_runs;
                    parallel.refused_us += kept.us;
                    parallel.refused_per_us[kept_id] += kept.us;
                }
            }
        }
        // the first ticks kept on this thread while a storage they name was not laid yet, by name (the balance line)
        for (uint32_t member : unready_first) {
            const SystemRun& waited = runs[member];
            ++parallel.alone_ready_runs;
            parallel.alone_ready_us += waited.us;
            const char* unready_name = waited.system->name();
            const uint32_t unready_id = entt::hashed_string::value(unready_name);
            parallel.unready_us[unready_id] += waited.us;
            parallel.unready_names[unready_id] = unready_name;
        }
        // THE COST OF HANDING A LEVEL OUT ENDS WITH ITS RUN (F2079 rule 7, register B4239): the births, the level ends
        // of the libraries and the lane journal below are applied on this thread for every level, handed or kept, so
        // they are no cost of the lanes. Read after them, the wall time held that apply (kernel budget run 1797780244:
        // hand-out cost 1087 us per level, 12475746 us kept on this thread by pays), and the gate weighed every level
        // against a cost it pays either way.
        const uint64_t level_us =
            static_cast<uint64_t>((utils::monotonic_nanos() - batch.start_ns) / utils::NANOS_PER_MICRO);
        // the places the creates outside the journal took at the head of the free list while the members ticked: the
        // front room of the next pass of this level holds twice the most of them (S0222)
        const size_t head_end = live.free_list();
        const uint64_t head_took = head_end > live_begin ? static_cast<uint64_t>(head_end - live_begin) : 0u;
        plan.head_most[l] = head_took > plan.head_most[l] ? head_took : plan.head_most[l];
        // the entities the members created through their journals stand live before anything else of the level end
        const int64_t births_begun_ns = utils::monotonic_nanos();
        // the places the members took past their slices are laid first, on this thread with no lane running (B4328)
        size_t past_end = 0u;
        for (const auto& [place, slice] : parallel.births) {
            (void)place;
            const size_t last = slice.past == 0u ? 0u : past_position(slice, slice.past - 1u) + 1u;
            past_end = last > past_end ? last : past_end;
        }
        const size_t before_past = live.size();
        if (past_end > before_past) {
            (void)lay_free_places(live, past_end - live.free_list());
        }
        const uint64_t past_laid = static_cast<uint64_t>(live.size() - before_past);
        apply_lane_births(parallel, registry);
        // what the members kept for the level end goes in now, on this thread, before the next level reads it
        const int64_t ends_begun_ns = utils::monotonic_nanos();
        if (const auto* book = registry.ctx().find<LevelEndBook>(); book != nullptr) {
            for (size_t e = 0u; e < book->ends.size(); ++e) {
                book->ends[e](registry, book->contexts[e]);
            }
        }
        // the structural changes go last: the level ends of the libraries (the hub journal) still find every entity
        // the level started with
        const int64_t journal_begun_ns = utils::monotonic_nanos();
        apply_lane_journal(parallel, registry);
        // the shares and the members both stand in serial order, so each share is looked for from the last one on
        size_t share_at = 0u;
        for (const LaneJournalShare& share : parallel.journal_level) {
            for (size_t asked = 0u; asked < members.size(); ++asked) {
                const SystemRun& made = runs[members[share_at]];
                if (made.index == share.place) {
                    const char* name = made.system->name();
                    LaneJournalShare& sum = parallel.journal_shares[entt::hashed_string::value(name)];
                    sum.name = name;
                    sum.changes += share.changes;
                    sum.emplaces += share.emplaces;
                    sum.gone += share.gone;
                    sum.left += share.left;
                    sum.apply_ns += share.apply_ns;
                    sum.destroy_ns += share.destroy_ns;
                    break;
                }
                share_at = share_at + 1u < members.size() ? share_at + 1u : 0u;
            }
        }
        // the four parts of the level go onto the note of the pass (register P1196): a measurement only
        if (auto* pass_frame = registry.ctx().find<PassSystemsNote>(); pass_frame != nullptr) {
            const int64_t level_done_ns = utils::monotonic_nanos();
            pass_frame->level_run_us += level_us;
            pass_frame->level_births_us +=
                static_cast<uint64_t>((ends_begun_ns - births_begun_ns) / utils::NANOS_PER_MICRO);
            pass_frame->level_ends_us +=
                static_cast<uint64_t>((journal_begun_ns - ends_begun_ns) / utils::NANOS_PER_MICRO);
            pass_frame->level_journal_us +=
                static_cast<uint64_t>((level_done_ns - journal_begun_ns) / utils::NANOS_PER_MICRO);
            pass_frame->levels += 1u;
        }
        // A REFUSED CREATE NAMES ITS SYSTEM (register B4380): the entity it was to carry is lost for this tick, and only
        // the balance at the end of the App counted it. One line at the first refusal of a system and at every doubling
        // of its count, so a system refused in every pass is seen and floods nothing
        for (LaneJournal& lane : parallel.journals) {
            for (const uint32_t place : lane.refused) {
                ++parallel.births_refused;
                for (uint32_t member : members) {
                    if (runs[member].index != place) {
                        continue;
                    }
                    const char* name = runs[member].system->name();
                    LaneJournalShare& sum = parallel.journal_shares[entt::hashed_string::value(name)];
                    sum.name = name;
                    ++sum.refused;
                    if ((sum.refused & (sum.refused - 1u)) == 0u) {
                        log::warn(log::WRN::CAT::CAPACITY_REACHED, name, "journal_create_place",
                                  static_cast<float>(sum.refused), static_cast<float>(parallel.births_refused));
                    }
                    break;
                }
            }
            lane.refused.clear();
        }
        // THE JOIN IS THE LEVEL'S, NEVER THE NEXT SYSTEM'S: the calling thread slept in pool->run until the last
        // lane ended, and the window of the next slow run ticked alone counts from main_mark; left where it stood,
        // that window held the sleep of the join (GisLyrAnroMineSystem computed 2002 us and stood 112111 us off the
        // core in a window of 114113 us while its own tick took at most 19 us). The members measured their own
        // windows on their lanes, so the mark moves to the level end, read after the level's wall time so the
        // reading never counts into the cost of handing a level out
        main_mark = thread_reading();
        uint64_t longest_us = 0u;
        uint64_t ticked_us = 0u;
        for (uint32_t member : members) {
            plan.ticked[runs[member].index] = 1u;
            plan.last_us[runs[member].index] = runs[member].us;
            ticked_us += runs[member].us;
            longest_us = runs[member].us > longest_us ? runs[member].us : longest_us;
            parallel.member_us += pays ? runs[member].us : 0u;
            parallel.member_cpu_us += pays ? runs[member].cpu_us : 0u;
            parallel.member_lane_us += pays ? runs[member].cpu_wall_us : 0u;
        }
        // the cost of handing a level out: its wall time beyond what its lanes need for it. EACH READING MOVES THE COST
        // BY ONE STEP TOWARD ITSELF (B4354, AC-AVT-ECS-0007): a step up and a step down are alike, so the cost settles
        // where as many readings lie above as below. Halved toward each reading it followed the preempted levels: the
        // kernel budget run 1797846391 ended at 361 us per level while its 73733 handed levels stood 96 us each with
        // their work in it, and 7403908 us of systems were kept on this thread against that cost. THE FIRST HANDED LEVEL
        // WAKES LANES THAT NEVER RAN (parallel_pass starts them, LevelPool::start), so its wall time holds their first
        // wake and no steady hand-out: it is never taken as the cost, and the next level that pays goes out and
        // measures it. A level kept on this thread handed nothing and measures no cost.
        if (pays) {
            parallel.handed_runs += members.size();
            parallel.handed_us += level_us;
            const uint64_t need_us = lanes_need_us(ticked_us, longest_us, members.size(), parallel.lane_count);
            const uint64_t handed_us = level_us > need_us ? level_us - need_us : 0u;
            if (parallel.handed_levels != 0u) {
                const uint64_t step_us = parallel.dispatch_us / DISPATCH_STEP_PART + 1u;
                if (parallel.dispatch_us == 0u) {
                    parallel.dispatch_us = handed_us > 0u ? handed_us : 1u;
                } else if (handed_us > parallel.dispatch_us) {
                    parallel.dispatch_us += step_us;
                } else if (handed_us < parallel.dispatch_us) {
                    // never back to 0, which stands for a cost no level measured yet
                    parallel.dispatch_us = parallel.dispatch_us > step_us ? parallel.dispatch_us - step_us : 1u;
                }
                parallel.dispatch_sum_us += handed_us;
            }
            ++parallel.handed_levels;
            handed_any = true;
        }
        const size_t live_end = live.free_list();
        const size_t places_end = live.size();
        const uint64_t pools_end = storage_count(registry);
        // THE BIRTHS OF A LEVEL BELONG TO EACH CREATOR BY ITS OWN SLICE (B3997): the plan lets as many creators meet
        // in one level as their sets allow, so the live count of the level names none of them. What a creator took
        // from its slice is its births, and with what its slice refused it is what its next slice lays; set for the
        // last creator only, every other one kept an empty slice from its second pass on, and each create it made was
        // refused (AC-AVT-ECS-0020: 62 of 64 creators at 100 off in every pass).
        SystemRun* creator = nullptr;
        uint64_t grown = past_laid;  // laid at the level end beside no lane, never a create that grew the storage
        uint64_t births = 0u;
        for (uint32_t member : members) {
            SystemRun& made = runs[member];
            if (!plan.plan.sets[made.index].creates) {
                continue;
            }
            creator = &made;
            const auto slice = parallel.births.find(made.index);
            if (slice == parallel.births.end()) {
                continue;
            }
            made.born = static_cast<uint64_t>(slice->second.next - slice->second.first) + slice->second.past;
            made.gone = 0u;
            births += made.born;
            uint64_t& most = plan.born_most[made.index];
            // a create journal.create refused past its slice counts as a birth wanted: the next level lays it
            const uint64_t wanted = made.born + slice->second.refused;
            most = wanted > most ? wanted : most;
        }
        if (creator != nullptr) {
            // the entities the level destroyed through the journals, on its last creator as the level's count: what
            // stood at its start and was born in it, less what stands at its end
            const uint64_t stood = static_cast<uint64_t>(live_begin) + births;
            creator->gone = stood > static_cast<uint64_t>(live_end) ? stood - static_cast<uint64_t>(live_end) : 0u;
            // A CREATE PAST THE LAID PLACES GROWS THE ENTITY STORAGE: a birth through a slice and a destroy only move
            // the free list, so the storage holds more places at the level end only where a create made one beyond
            // the places laid for the level and the ones a first tick laid on this thread
            const size_t grew = places_end > places_begin ? places_end - places_begin : 0u;
            if (grew > grown) {
                // a creator took more than the free places laid for it: its create grew the entity storage beside the
                // readers of its level, so every creator of the level ticks alone from now on, until its plan is built
                // anew; the storage alone does not say which of them made the place
                for (uint32_t member : members) {
                    if (plan.plan.sets[runs[member].index].creates) {
                        plan.plan.sets[runs[member].index].alone = true;
                    }
                }
                log::warn(log::WRN::CAT::INPUT_INCOMPLETE, "App", "parallel_level_born", static_cast<float>(grew),
                          static_cast<float>(laid_free));
                log::info("[App] parallel level {} of {}: its creators grew the entity storage by {} places beside {} "
                          "laid free places, last {}; they tick alone from now on",
                          l, schedule_name(schedule), grew, laid_free, creator->system->name());
            }
        } else if (live_end != live_begin) {
            /* ONE LINE PER EDGE, NOT PER PASS (register P1121, AC-AVT-ECS-0007): a level whose members destroy
             * entities with no creator row changes the live count in every pass, and the two lines here were written
             * on this thread in each of them (1818 for HubHostValRlsSystem in the 900 passes of the kernel budget run
             * 1797709259). The level names it when it begins, and the line where it ends carries the passes between. */
            const size_t first = runs[members[0]].index;
            ++plan.live_moves[first];
            if (plan.live_moved[first] == 0u) {
                plan.live_moved[first] = 1u;
                log::warn(log::WRN::CAT::INPUT_INCOMPLETE, "App", "parallel_level_live", static_cast<float>(live_end),
                          static_cast<float>(live_begin));
                log::info("[App] parallel level {} of {}: {} systems changed the live count from {} to {} without a "
                          "creator in the access table, first {}, pass {} of it since the plan was built",
                          l, schedule_name(schedule), members.size(), live_begin, live_end,
                          runs[members[0]].system->name(), plan.live_moves[first]);
            }
        } else if (plan.live_moved[runs[members[0]].index] != 0u) {
            plan.live_moved[runs[members[0]].index] = 0u;
            log::info("[App] parallel level {} of {}: the live count stood again, first {}, after {} passes that "
                      "changed it since the plan was built",
                      l, schedule_name(schedule), runs[members[0]].system->name(),
                      plan.live_moves[runs[members[0]].index]);
        }
        if (!pays && pools_end != pools_begin) {
            // a level kept on this thread lays its storages beside no lane: the line names the level (B2796), the
            // present storages are read anew, and its members stay members
            log::info("[App] {} storages laid by level {} of {} on this thread ({} members, first {}): {} to {}",
                      pools_end - pools_begin, l, schedule_name(schedule), members.size(),
                      runs[members[0]].system->name(),
                      (registry.storage().begin() + static_cast<std::ptrdiff_t>(pools_begin))->second.type().name(),
                      (registry.storage().begin() + static_cast<std::ptrdiff_t>(pools_end - 1u))->second.type().name());
            refresh_present(parallel, registry);
        } else if (pools_end != pools_begin) {
            // A STORAGE LAID BESIDE ANOTHER LANE NEVER IS LAID SO AGAIN (F2079 point 5, B3936): the registry inserts
            // a new storage into its pools map, and a lane that looks a pool up or lays one at the same time reads
            // or frees a moved bucket. The access table did not name the storage, so every member of this level
            // ticks alone from now on, until its plan is built anew; the line names each of them and the ids laid.
            log::warn(log::WRN::CAT::INPUT_INCOMPLETE, "App", "parallel_level_storages", static_cast<float>(pools_end),
                      static_cast<float>(pools_begin));
            log::info("[App] parallel level {} of {}: {} systems laid {} storages beside each other, ids {} to {}; "
                      "the access table did not name them, its members tick alone from now on",
                      l, schedule_name(schedule), members.size(), pools_end - pools_begin,
                      (registry.storage().begin() + static_cast<std::ptrdiff_t>(pools_begin))->first,
                      (registry.storage().begin() + static_cast<std::ptrdiff_t>(pools_end - 1u))->first);
            for (uint32_t member : members) {
                plan.plan.sets[runs[member].index].alone = true;
                log::info("[App] parallel level {} of {}: {} ticks alone from now on", l, schedule_name(schedule),
                          runs[member].system->name());
            }
            refresh_present(parallel, registry);
        }
    }
    // THE GATE NEVER SHUTS FOR GOOD: the cost of handing out is measured only on a handed level, so a reading one
    // preempted level drove up would keep every level of every later pass on this thread. A call that handed none
    // and kept a level moves the cost half the way to just under the largest gain it kept, so that level goes out
    // within a few passes and measures the cost anew.
    if (!handed_any && best_kept_us > 0u && parallel.dispatch_us >= best_kept_us) {
        parallel.dispatch_us = (parallel.dispatch_us + best_kept_us - 1u) / 2u;
    }
}

/**
 * GRACEFUL SHUTDOWN WITHOUT A SIGNAL HANDLER
 *
 * SIGINT/SIGTERM set the run flag of the App to false, so App::run() leaves its loop and
 * App::shutdown() runs the on_stop of every system. It is set up centrally in App::startup(), so
 * that ALL tier servers (world/reasoning/replica/engine/dist) get the teardown; all five mains
 * call run(), none runs a loop of its own.
 *
 * NO HANDLER, because the rule SIGNAL_HANDLERS_FORBIDDEN forbids it with the reason "Use ECS event
 * pattern", and that is no formality: a handler runs in signal context and may do almost nothing
 * there - no malloc, no lock, no registry access. It could only do an atomic store and would need
 * a global App* pointer to reach the instance at all. The rule carries `file_filter: null` and
 * holds in EVERY file of the tree, the five main.cpp included, so moving the handler elsewhere
 * would solve nothing.
 *
 * THE SIGNALS ARE BLOCKED for the process and delivered through a signalfd. With that there is no
 * asynchronous callback, no signal context, no async-signal-safety restriction and no global App*
 * pointer. The signal is an EVENT the tick picks up - literally what the rule message asks for.
 *
 * THE PRICE, named honestly: the flag falls at the next tick, not at once (at most 16.7 ms at
 * 60 Hz). Irrelevant when shutting down. With a HANGING system a handler would be equally
 * helpless: it would set the flag at once, but the loop would never come back to the query.
 *
 * THE DESCRIPTOR LIVES IN A COMPONENT, not in a file variable: the rule GLOBAL_VARIABLE_FORBIDDEN
 * ("Use Components or registry.ctx()") points to the same form as the first one. Without signal
 * context the state may live where ECS state lives. See EcsAppStaShtdComponent - the PRESENCE of
 * the component means "watch armed", which is why the descriptor needs no invalid value.
 */

/**
 * Sets up the delivery and returns the descriptor, or a negative value.
 *
 * pthread_sigmask BLOCKS the signals for the whole process - without it SIGINT would keep its
 * default action (immediate death) and the signalfd would never see anything. SIGHUP is in the
 * mask: a terminal hangup must not kill a headless tier server, and a blocked delivery does
 * exactly what SIG_IGN would do.
 *
 * SIGPIPE STANDS THERE FOR THE SAME REASON. The tier runs in a pipeline whose reader is the
 * ase-logview (core/ase-console - it creates the pipe, starts the tier as its child and reads its
 * stdout), and the boot phase writes its progress table to stdout. When the viewer leaves the
 * window while the server still writes, the next write would kill it at once and silently - no
 * core dump, no journal, no shutdown line (logview_main.cpp:951 describes exactly this death).
 * Blocked it cannot kill; the write fails with EPIPE, which is the right way.
 *
 * ONE PLACE FOR ALL FIVE TIERS: without this line, whether SIGPIPE kills a tier would depend on
 * whether one of the libraries it happens to load ignores it - a property by accident of the load
 * list. Set here, it holds for all five tiers alike.
 *
 * THIS LINE STAYS. SIGPIPE is not the console's way of ending the tier. The double Ctrl+C
 * safeguard lives in the CONSOLE (core/ase-console): it holds the first press, it sends SIGTERM
 * on the second, and it keeps the tier in a process group of its own so that no key press hits it
 * directly. Nothing about that stands in this mask.
 */
int open_shutdown_watch() {
    // The argument -1 means "create a new descriptor"; the same value comes back on failure.
    // Both are POSIX and stand here locally, not at file level.
    constexpr int NewDescriptor = -1;

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGPIPE);

    if (pthread_sigmask(SIG_BLOCK, &mask, nullptr) != 0) {
        return NewDescriptor;
    }
    return ::signalfd(NewDescriptor, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
}

/**
 * Picks up a pending stop signal. true means "the operator wants to end".
 *
 * Non-blocking: when nothing is pending, ::read returns -1 with EAGAIN and the tick goes on.
 * SIGHUP and SIGPIPE are read and DISCARDED - they are blocked so that they do not kill, not so
 * that they end. Without this read they would stay in the descriptor.
 *
 * SIGINT COUNTS AS A WISH TO END. The double confirmation of the viewer is right, but its place is
 * the viewer: a tier runs on a VM of its own, under systemd, without keyboard and without console,
 * and a terminal gesture built into it would make it unendable exactly where nobody can trigger
 * the gesture - an SSH or Mosh session in which an operator starts the binary in the foreground
 * would not react to Ctrl+C at all.
 *
 * WHERE THE GESTURE LIVES: in the console that shows it. The ase-logview starts the tier as its
 * own child in a PROCESS GROUP OF ITS OWN (core/ase-console, spawn_in_group) - the terminal
 * delivers Ctrl+C only to the foreground group, so the tier gets none, and on the second press the
 * console sends it SIGTERM. The safeguard hangs on a process group instead of a special rule in a
 * headless service, and it ships with the console binary.
 *
 * SIGHUP AND SIGPIPE STAY DISCARDED, for two different reasons: a terminal hangup must not kill a
 * headless tier, and a closed viewer is no wish to stop - its write error is called EPIPE and is
 * handled where the write happens. Taking them out of the MASK would mean letting them kill;
 * taking them out of this LIST would mean ending on a signal that does not mean ending.
 */
bool shutdown_requested(int fd) {
    bool requested = false;
    struct signalfd_siginfo info {};
    while (::read(fd, &info, sizeof(info)) == static_cast<long>(sizeof(info))) {
        const bool is_quit_request = info.ssi_signo != static_cast<uint32_t>(SIGHUP) &&
                                     info.ssi_signo != static_cast<uint32_t>(SIGPIPE);
        if (is_quit_request) {
            requested = true;
        }
    }
    return requested;
}

/**
 * Gives the delivery back. After the mask is lifted the default action holds again - a second
 * Ctrl+C during teardown ends hard instead of running into a half torn-down App.
 *
 * LIFTING A MASK RESTORES THE DEFAULT ONLY WHERE THE DISPOSITION IS THE DEFAULT. A process started
 * as a background job of a shell without job control inherits SIG_IGN for SIGINT/SIGQUIT across
 * exec (POSIX), and then this emergency exit has no effect. The console starts the tier itself, by
 * fork/exec without an intermediate shell (core/ase-console, spawn_in_group), so no ignoring is
 * inherited and the sentence above holds. It is not the safeguard either: that a single key press
 * does not end the tier is decided by the console's process group, not by its signal mask.
 *
 * BETWEEN arming and teardown a blocked signal becomes pending and is never discarded - SIG_IGN
 * does NOT win there (cross-checked with a signalfd test program).
 */
void close_shutdown_watch(int fd) {
    // SIGPIPE IS LEFT OUT HERE ON PURPOSE AND STAYS BLOCKED. The other three are released so a
    // second Ctrl+C can cut the teardown short - SIGPIPE means no ending, it hits the server
    // exactly when the viewer leaves the window during shutdown. Released, it would kill the
    // tier BEFORE its shutdown lines are in the log file; that is the death without a trace from
    // logview_main.cpp:990. The process ends right after this, so a block left in place costs
    // nothing.
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    pthread_sigmask(SIG_UNBLOCK, &mask, nullptr);
    ::close(fd);
}

/**
 * The lane, counted from 1, the calling thread ticks a handed level member of the pass on; 0 off a lane, where the
 * caller makes the change itself. The caller looks the pass up ONCE and keeps it for the entry it takes (register
 * P1118, AC-AVT-ECS-0007): every journal entry of a lane asked the context twice, once for the lane and once for the
 * pass, so GisTrrMcroHndSynSystem paid two lookups for each of the eight entries of a handed row. It takes the pass and
 * never the registry: the generator of the access table (system_access.json) reads a registry handed to a helper as a
 * coupling it cannot see and runs every system whose journal reaches it alone (AC-AVT-ECS-0022).
 */
uint32_t ticking_lane(const ParallelPass& pass) noexcept {
    const pthread_t self = pthread_self();
    for (uint32_t index = 0u; index < pass.lane_count; ++index) {
        if (pass.lane_ticking[index].load(std::memory_order_relaxed) != 0u &&
            pthread_equal(pass.lane_threads[index].load(std::memory_order_relaxed), self) != 0) {
            return index + 1u;
        }
    }
    return 0u;
}

/**
 * THE PLACE OF ONE CREATE ON ONE LANE, ITS PASS, LANE AND SLICE RESOLVED (register P1226, AC-AVT-ECS-0007).
 * lane_journal_create resolves them for one call, lane_journal_create_held once for a whole tick (journal_bulk.hpp);
 * both take the place here, so a tick that holds its lane leaves the journal its single calls would leave; it answers
 * false for a refused create, which it counts. take_lane_birth keeps the create entry for the place, a birth block
 * (P1508) its record. slice is nullptr for a member that holds none. The member reads only its own slice, laid on the
 * frame thread before the level; no lane grows the map, so the slice it found stays where it is for the whole level.
 */
bool take_lane_place(Registry& registry, ParallelPass& pass, uint32_t lane, LaneBirthSlice* slice, Entity& entity) {
    const uint32_t place = pass.lane_places[lane - 1u];
    // THE SLICE STEPS OVER WHAT THE HEAD TOOK (register B4380): only the member itself moves the head while it ticks, by a
    // create outside the journal (level_plan.cpp entity_meets). A place below the head lives already, so the slice goes
    // on at the head and none of its births is lost; emptied that way, its next birth goes past it below
    const size_t head = registry.storage<Entity>().free_list();
    if (slice != nullptr && slice->next < head) {
        LaneBirthSlice& own = *slice;
        own.first += head - own.next;
        own.next = head;
        own.end = own.end > head ? own.end : head;
    }
    // THE FIRST TICK OF A CREATOR TAKES THE ROW PAST THE SLICES (B4101, AC-AVT-KERNEL-0011): its slice is empty, so
    // every create of it goes below. No two creators name one place there (B4000, AC-AVT-SKILL-0005) and no slice
    // moves, so a creator's ids follow its plan position and its own count, never which creator ticked first
    // A BURST PAST THE SLICE LOSES NO ENTITY (B4328): the member takes its next place past it (past_position). A free
    // place that stands is read as a place of the slice is; one behind the storage carries its position as its number,
    // so it is known before the level end lays it. apply_lane_births makes both live like every other. At the entity
    // mask the create is refused as before
    if (slice != nullptr && slice->next == slice->end && slice->past_step != 0u) {
        using EntityTraits = entt::entt_traits<Registry::entity_type>;
        const size_t position = past_position(*slice, slice->past);
        if (position < static_cast<size_t>(EntityTraits::entity_mask)) {
            entity = position < slice->past_behind
                         ? registry.storage<Entity>().data()[position]
                         : EntityTraits::construct(static_cast<EntityTraits::entity_type>(position), {});
            ++slice->past;
            return true;
        }
    }
    // a slice ends past the laid places where laying stopped at the entity mask (lay_free_places, B4002), and a system
    // whose access row names no create has no slice: the create is refused and the level end names the system
    if (slice == nullptr || slice->next == slice->end || slice->next >= registry.storage<Entity>().size()) {
        entity = NullEntity;
        pass.journals[lane - 1u].refused.push_back(place);
        if (slice != nullptr) {
            ++slice->refused;
        }
        return false;
    }
    entity = registry.storage<Entity>().data()[slice->next];
    ++slice->next;
    return true;
}

/** The create of one lane: the place take_lane_place hands, kept as one create entry; a refused one keeps nothing. */
bool take_lane_birth(Registry& registry, ParallelPass& pass, uint32_t lane, LaneBirthSlice* slice, Entity& entity) {
    if (take_lane_place(registry, pass, lane, slice, entity)) {
        keep_lane_entry(pass, lane, LaneJournalEntry{LaneJournalKind::Create, entity});
    }
    return true;
}

/**
 * THE EMPLACE OF ONE LANE, ITS PASS AND LANE RESOLVED (register P1226): the entry and the bytes of its value. The lane
 * writes only its own journal and its own byte store: no other lane touches them while the level runs.
 */
void take_lane_emplace(ParallelPass& pass, uint32_t lane, Entity entity, LaneJournalApply apply, const void* payload,
                       uint32_t size) {
    auto& bytes = pass.journals[lane - 1u].bytes;
    const uint64_t offset = static_cast<uint64_t>(bytes.size());
    // the payload lands in one copy (P1301): a resize first wrote zeros over the bytes the copy then wrote again
    if (size != 0u) {
        const auto* first = static_cast<const uint8_t*>(payload);
        bytes.insert(bytes.end(), first, first + size);
    }
    LaneJournalEntry entry{LaneJournalKind::Emplace, entity};
    entry.apply = apply;
    entry.payload = offset;
    keep_lane_entry(pass, lane, entry);
}

}  // anonymous namespace

// WHAT A LIBRARY LEARNS OF A HANDED LEVEL (level_lane.hpp)

uint32_t level_lane(Registry& registry) noexcept {
    const auto* pass = registry.ctx().find<ParallelPass>();
    return pass == nullptr ? 0u : ticking_lane(*pass);
}

bool level_shared(Registry& registry) noexcept {
    // a member of a level kept on the scheduler's thread ticks with its lane slot set, so its journal waits for the
    // level end, but no lane runs beside it: only a level handed to the pool shares the storage map
    const auto* pass = registry.ctx().find<ParallelPass>();
    return pass != nullptr && ticking_lane(*pass) != 0u && pass->lanes_beside;
}

uint32_t level_place(Registry& registry) noexcept {
    const auto* pass = registry.ctx().find<ParallelPass>();
    const uint32_t lane = pass == nullptr ? 0u : ticking_lane(*pass);
    return lane == 0u ? 0u : pass->lane_places[lane - 1u];
}

uint32_t level_lanes(Registry& registry) {
    return parallel_pass(registry).pool->lanes();
}

bool lane_journal_take(Registry& registry, Entity entity, LaneJournalKind kind) {
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        return false;
    }
    keep_lane_entry(*ticking, lane, LaneJournalEntry{kind, entity});
    return true;
}

bool lane_journal_release(Registry& registry, Entity entity, Registry::common_type& mark) {
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        return false;
    }
    LaneJournalEntry entry{LaneJournalKind::Destroy, entity};
    entry.mark = &mark;
    keep_lane_entry(*ticking, lane, entry);
    return true;
}

bool lane_journal_create(Registry& registry, Entity& entity) {
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        return false;
    }
    // the member reads only its own slice, laid on the frame thread before the level; no lane grows the map
    const auto slice = ticking->births.find(ticking->lane_places[lane - 1u]);
    return take_lane_birth(registry, *ticking, lane, slice == ticking->births.end() ? nullptr : &slice->second, entity);
}

bool lane_journal_emplace(Registry& registry, Entity entity, LaneJournalApply apply, const void* payload,
                          uint32_t size) {
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        return false;
    }
    take_lane_emplace(*ticking, lane, entity, apply, payload, size);
    return true;
}

// THE LANE OF ONE TICK, RESOLVED ONCE (journal_bulk.hpp, register P1226): the hold points to the pass and to the slot
// of its lane that names the slice of its member. It is made inside the tick of its member, where the lane slot
// tick_member set names this thread, and is never kept past the tick; the next hold of the lane writes the slot again.

LaneJournalHold lane_journal_hold(Registry& registry) {
    LaneJournalHold hold;
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        return hold;
    }
    const auto slice = ticking->births.find(ticking->lane_places[lane - 1u]);
    LaneJournalSlice& slot = ticking->lane_holds[lane - 1u];
    slot.slice = slice == ticking->births.end() ? nullptr : &slice->second;
    hold.pass = &ticking->lane_pass;
    hold.slice = &slot;
    hold.lane = lane;
    return hold;
}

bool lane_journal_create_held(Registry& registry, const LaneJournalHold& hold, Entity& entity) {
    return take_lane_birth(registry, *hold.pass->pass, hold.lane, hold.slice->slice, entity);
}

bool lane_journal_emplace_held(const LaneJournalHold& hold, Entity entity, LaneJournalApply apply, const void* payload,
                               uint32_t size) {
    take_lane_emplace(*hold.pass->pass, hold.lane, entity, apply, payload, size);
    return true;
}

// A CREATE AND ITS FIRST COMPONENTS IN ONE ENTRY (journal_bulk.hpp, register P1501, AC-AVT-ECS-0007): the hand-out of
// GisTrrMcroHndSynSystem kept a create and an emplace per request, create_us=569 lay_us=996 for 1920 rows in kernel run
// 1798028135-2. The birth is taken as every create is; a taken birth gets the bytes and the apply before its entry is
// kept, and a refused one keeps no entry and lays nothing.
bool lane_journal_create_emplace_held(Registry& registry, const LaneJournalHold& hold, Entity& entity,
                                      LaneJournalApply apply, const void* payload, uint32_t size) {
    ParallelPass& pass = *hold.pass->pass;
    LaneJournal& own = pass.journals[hold.lane - 1u];
    const size_t kept = own.entries.size();
    (void)take_lane_birth(registry, pass, hold.lane, hold.slice->slice, entity);
    if (entity == NullEntity || own.entries.size() == kept) return true;
    LaneJournalEntry& born = own.entries.back();
    born.payload = static_cast<uint64_t>(own.bytes.size());
    born.apply = apply;
    if (size != 0u) {
        const auto* first = static_cast<const uint8_t*>(payload);
        own.bytes.insert(own.bytes.end(), first, first + size);
    }
    ++own.segments.back().emplaces;  // keep_lane_entry counted the entry as a create before it carried the apply
    return true;
}

// THE BIRTHS OF ONE TICK IN ONE ENTRY (journal_bulk.hpp create_block, register P1508, AC-AVT-ECS-0007): the hand-out of
// GisTrrMcroHndSynSystem kept one create entry per request, the costliest system of the kernel budget at Dissemination.
// The place is taken as every create takes it; the first birth of a member's tick keeps ONE create entry, and every
// further one chains its record behind the last in the byte store of the lane. A refused create keeps nothing.
bool lane_journal_create_block_held(Registry& registry, const LaneJournalHold& hold, Entity& entity,
                                    LaneJournalApply apply, const void* payload, uint32_t size) {
    ParallelPass& pass = *hold.pass->pass;
    LaneJournal& own = pass.journals[hold.lane - 1u];
    if (!take_lane_place(registry, pass, hold.lane, hold.slice->slice, entity)) return true;
    const uint64_t at = static_cast<uint64_t>(own.bytes.size());
    const LaneBlockBirth record{entity, size, apply, 0u};
    const auto* head = static_cast<const uint8_t*>(static_cast<const void*>(&record));
    own.bytes.insert(own.bytes.end(), head, head + sizeof(LaneBlockBirth));
    if (size != 0u) {
        const auto* first = static_cast<const uint8_t*>(payload);
        own.bytes.insert(own.bytes.end(), first, first + size);
    }
    // the block stands in the segment of the ticking member: the next member of the lane opens its own
    const bool open = own.block_at < own.entries.size() && own.entries[own.block_at].births != 0u &&
                      own.segments.back().place == pass.lane_places[hold.lane - 1u] &&
                      own.block_at >= own.segments.back().begin;
    if (open) {
        LaneBlockBirth last;
        std::memcpy(&last, own.bytes.data() + own.block_last, sizeof(LaneBlockBirth));
        last.next = at;
        std::memcpy(own.bytes.data() + own.block_last, &last, sizeof(LaneBlockBirth));
        ++own.entries[own.block_at].births;
    } else {
        keep_lane_entry(pass, hold.lane, LaneJournalEntry{LaneJournalKind::Create, entity});
        own.block_at = own.entries.size() - 1u;
        own.entries[own.block_at].births = 1u;
        own.entries[own.block_at].payload = at;
    }
    own.block_last = at;
    ++own.segments.back().emplaces;  // each birth lays its parts at the level end, as an emplace does
    return true;
}

// THE REMOVE OF A HELD LANE (register P1288): the entry lane_journal_remove keeps, on the lane the hold resolved once
bool lane_journal_remove_held(const LaneJournalHold& hold, Entity entity, uint32_t storage) {
    keep_lane_entry(*hold.pass->pass, hold.lane, LaneJournalEntry{LaneJournalKind::Remove, entity, storage});
    return true;
}

bool lane_journal_remove(Registry& registry, Entity entity, uint32_t storage) {
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        return false;
    }
    keep_lane_entry(*ticking, lane, LaneJournalEntry{LaneJournalKind::Remove, entity, storage});
    return true;
}

bool lane_journal_holders(Registry& registry, uint32_t storage) {
    ParallelPass* ticking = registry.ctx().find<ParallelPass>();
    const uint32_t lane = ticking == nullptr ? 0u : ticking_lane(*ticking);
    if (lane == 0u) {
        // OFF A LANE THE HOLDERS GO AT ONCE, AND A STORAGE NOBODY LAID STAYS UNLAID (B4101, F2079 4.10,
        // AC-AVT-KERNEL-0011): the storage is looked up by its id, as the apply of a lane does, never laid by a view of
        // the type. Laid by the view, a mark nobody set left an empty storage only in the runs whose destroyer ticked
        // off a lane, and one lane and every lane then held different storages at pass 2 (kernel run 1797912478).
        if (auto* pool = registry.storage(storage); pool != nullptr) {
            destroy_held(registry, pool->begin(), pool->end());
        }
        return true;
    }
    keep_lane_entry(*ticking, lane, LaneJournalEntry{LaneJournalKind::Holders, NullEntity, storage});
    return true;
}

bool announce_pass_state(PassStateLay lay) {
    announced_pass_states().push_back(lay);
    return true;
}

void keep_pass_state(Registry& registry, uint32_t storage, PassStateSettle settle) {
    auto* book = registry.ctx().find<PassStateBook>();
    if (book == nullptr) {
        book = &registry.ctx().emplace<PassStateBook>();
    }
    for (const uint32_t kept : book->storages) {
        if (kept == storage) {
            return;  // a second owner start of the same type keeps one settling
        }
    }
    book->storages.push_back(storage);
    book->settles.push_back(settle);
}

void on_level_end(Registry& registry, LevelEnd fn, void* context) {
    auto* book = registry.ctx().find<LevelEndBook>();
    if (book == nullptr) {
        book = &registry.ctx().emplace<LevelEndBook>();
    }
    book->ends.push_back(fn);
    book->contexts.push_back(context);
}

// APP IMPLEMENTATION (Orchestrator)

App::App()
    : App(APP_LIFE_PROCESS) {
}

App::App(uint8_t lifecycle)
    : tick_scheduler_(std::make_unique<internal::TickScheduler>())
    , system_registry_(std::make_unique<internal::SystemRegistry>())
    , lifecycle_(lifecycle) {
}

App::~App() = default;

void App::finalize_system(Schedule schedule, std::unique_ptr<System> system,
                          ase::containers::Vector<std::string> after, int priority,
                          std::string source, std::string version) {
    std::string name = system->name();
    // the object and its name, so the level plan hands its row only to this object (RegisteredSystems)
    auto& ctx = world_.registry().ctx();
    auto& registered = ctx.contains<RegisteredSystems>() ? ctx.get<RegisteredSystems>() : ctx.emplace<RegisteredSystems>();
    registered.names[system.get()] = static_cast<uint32_t>(entt::hashed_string::value(name.c_str()));
    std::string src = source.empty() ? current_source_ : std::move(source);
    std::string ver = version.empty() ? current_version_ : std::move(version);
    system_registry_->add_system(schedule, std::move(system), std::move(name), std::move(src),
                          std::move(ver), std::move(after), priority);
}

App& App::declare_module_plane(std::string_view module, uint8_t plane) {
    system_registry_->set_module_plane(std::string(module), plane);
    return *this;
}

void App::startup() {
    /**
     * BLOCK FIRST, PROCESS LATER - and the separation of these two steps is the whole point. The
     * descriptor comes into being HERE, before the boot; it is read only once the component
     * stands below. A blocked signal is not lost, it stays pending: a Ctrl+C during the boot does
     * not reach the half-built App, but it is picked up at the first tick after the boot and takes
     * the tier down cleanly.
     *
     * WHY THE BLOCK COMES BEFORE THE BOOT: a signal that arrives before the watch reads would
     * otherwise be lost, whatever disposition stood before. And the window is not short: it spans
     * the WHOLE boot with all its retries. A tier whose connection hangs in retry must still end
     * on Ctrl+C.
     *
     * ONLY WHEN THE APP OWNS THE PROCESS. An embedded App (APP_LIFE_HOST, Godot in the Vivarium
     * client) does not touch the signals: the mask holds for the WHOLE process, and there SIGINT,
     * SIGTERM, SIGHUP and SIGPIPE belong to the host and its platform. Blocked and picked up
     * through a signalfd, they would never reach the host again. Without a watch no
     * EcsAppStaShtdComponent comes into being below, so tick() reads no signal and shutdown()
     * closes no descriptor this App did not open itself.
     */
    const bool host_owned = (lifecycle_ == APP_LIFE_HOST);
    // Host-owned the value is never read - the early return below comes before every query.
    const int watch_fd = host_owned ? 0 : open_shutdown_watch();

    // Sort systems by dependencies (FIXED: no null pointer bug)
    auto errors = internal::sort_systems_by_dependencies(*system_registry_);
    if (!errors.empty()) {
        // Log cycle errors but continue (systems run in original order)
        for (const auto& err : errors) {
            // Error already logged by dependency_sorter
            (void)err;
        }
    }

    // THE PARALLEL PASS AND ITS LANES STAND BEFORE THE BOOT (F2079 rule 4.10, register D3115): laid lazily, the first
    // run_schedule laid them, and the start of every lane thread fell into the wall time of the first pass
    (void)parallel_pass(world_.registry());

    // Mark boot started — systems added after this point are queued as pending
    system_registry_->mark_boot_started();

    // Print boot log and call on_start for each system
    internal::BootLoggerConfig boot_config;
    boot_config.boot_delay_us = boot_delay_us_;
    // The terminal belongs to the host: on_start runs unchanged, only the table is left out.
    // An App without a system draws no table either: a title and a frame with no row under
    // them say nothing the count would not.
    boot_config.render_terminal_table = !host_owned && system_registry_->total_count() > 0;
    internal::print_boot_sequence(*system_registry_, world_, boot_config);

    // Late-System-Registration: if on_start() added new systems (e.g., dlopen modules),
    // re-sort and boot the pending systems. Their on_start() runs in boot_pending_systems.
    if (system_registry_->has_pending()) {
        internal::sort_systems_by_dependencies(*system_registry_);
        internal::boot_pending_systems(*system_registry_, world_, boot_config);
    }

    // the storages of the App and of the kept types stand before the first run (AC-AVT-ECS-0023), after every on_start
    lay_app_storages(world_.registry());

    // THE PLAN OF EVERY SCHEDULE STANDS BEFORE ITS FIRST PASS (F2079, register P1201, AC-AVT-ECS-0019): built lazily,
    // the first pass of a schedule built its level plan on the calling thread while the lanes waited, and the share of
    // that pass stood at 0.271837 against 0.54 (budget run 2026-12-21 02:16, reached 0 samples). A run_if added later
    // changes the key of the plan and builds it anew in its pass, as before.
    {
        ParallelPass& parallel = parallel_pass(world_.registry());
        const auto& idx_map = system_registry_->infos_by_schedule();
        const auto& infos = system_registry_->infos();
        for (const auto& [schedule, indices] : idx_map) {
            const auto& systems = system_registry_->systems_for(schedule);
            if (systems.size() <= 1u) {
                continue;  // a schedule of one system ticks it alone and never asks for a plan (tick_runs)
            }
            (void)plan_for(parallel, schedule, systems, &indices, infos,
                           world_.registry().ctx().find<RunConditionTable>(),
                           world_.registry().ctx().find<RegisteredSystems>());
        }
    }

    // Run Lifecycle schedules (Initialization → Configuration) once at startup: systems
    // registered in Initialization or Configuration need their tick() invoked once so effects
    // like MongoDB store_pool() actually fire. Initialization runs before Configuration.
    run_schedule(Schedule::Initialization, 0.0f);
    run_schedule(Schedule::Configuration, 0.0f);

    running_.store(true);
    last_frame_time_ = utils::monotonic_nanos();

    /**
     * ARM the watch, now that the boot is through: Ctrl+C (SIGINT) or a kill (SIGTERM) break the
     * run loop so shutdown() runs the on_stop teardown. SIGHUP is swallowed (a terminal hangup
     * must not kill a headless tier server).
     *
     * BLOCKED ABOVE, READ FROM HERE ON - the two steps are separate on purpose. The component is
     * the switch: only its presence lets App::tick() query the descriptor. A signal from the boot
     * phase lies pending until then and is picked up at the first tick; it reaches no half-built
     * App and is still not lost.
     *
     * WHEN ARMING FAILS, NO COMPONENT COMES INTO BEING - and then it reports itself instead of
     * silently being nothing. Without a watch the server keeps running, but Ctrl+C ends it hard:
     * on_stop is skipped, open connections and buffers are not torn down. That is exactly the
     * kind of failure that would be indistinguishable from "success without work".
     *
     * An embedded App opened no watch above and arms none here; a stop reaches it as a call of
     * shutdown() by the host, never as a signal.
     */
    if (host_owned) {
        return;
    }
    if (watch_fd < 0) {
        log::warn(log::WRN::CAT::HOST_OP_FAILED, "App", "shutdown_watch_arm",
                  "SIGINT/SIGTERM will terminate hard, on_stop will NOT run");
        return;
    }

    auto& registry = world_.registry();
    /**
     * The watch row takes one place of the live room, the mask less free_list() (the guard of the module time rows
     * below): a create beyond it aborts in entity_at. Without a place the watch is closed again and reports itself
     * like a failed arming: the host keeps running, a signal ends it hard.
     */
    const auto watch_alive = static_cast<uint32_t>(registry.storage<Entity>().free_list());
    const auto watch_ceiling = static_cast<uint32_t>(entt::entt_traits<Entity>::entity_mask);
    if (watch_alive >= watch_ceiling) {
        close_shutdown_watch(watch_fd);
        log::warn(log::WRN::CAT::CAPACITY_REACHED, "App", "shutdown_watch_row", static_cast<float>(watch_alive),
                  static_cast<float>(watch_ceiling));
        return;
    }
    const Entity watch_entity = registry.create();
    registry.emplace<EcsAppStaShtdComponent>(watch_entity).watch_fd =
        static_cast<int32_t>(watch_fd);
}

void App::shutdown() {
    // A DISSEMINATION ROUND IN FLIGHT ENDS WHOLE (PLAN_ASE_TICK T.7 point 2): its remaining slices run before the
    // teardown, so every system of the interval ran once.
    if (DissSliceRound* round = slice_round(world_.registry(), lifecycle_ == APP_LIFE_HOST); round != nullptr) {
        while (round->pending) {
            run_schedule(Schedule::Dissemination, round->dt);
        }
    }
    /**
     * Disarm the shutdown watch before teardown so a second Ctrl+C during shutdown reverts to
     * the default disposition (hard exit) instead of stalling on a tearing-down App.
     *
     * COLLECT first, then delete: no entity may be destroyed while a view is iterated. There is
     * exactly one - the vector is the FORM, not the amount.
     */
    auto& registry = world_.registry();
    ase::containers::Vector<Entity> watch_entities;
    auto watch_view = registry.view<EcsAppStaShtdComponent>();
    for (auto entity : watch_view) {
        close_shutdown_watch(static_cast<int>(watch_view.get<EcsAppStaShtdComponent>(entity).watch_fd));
        watch_entities.push_back(entity);
    }
    for (uint32_t i = 0; i < watch_entities.size(); ++i) {
        registry.destroy(watch_entities[i]);
    }

    /* THE STEADY LINE OF EVERY UNIT (register B4738, AC-AVT-ECS-0028): one line per unit@schedule, its runs and mean
     * from its row, then its costliest systems with their mean over the same runs and their worst run. */
    if (const auto* steady = registry.ctx().find<SystemSteadyBook>(); steady != nullptr) {
        ase::containers::HashMap<uint64_t, ase::containers::Vector<uint32_t>> by_unit;
        for (uint32_t c = 0; c < steady->cells.size(); ++c) {
            const SystemSteadyCell& cell = steady->cells[c];
            by_unit[(static_cast<uint64_t>(cell.info->mod_hash) << 32) | cell.sched].push_back(c);
        }
        for (auto& [key, members] : by_unit) {
            const auto row_it = mod_tim_rows_.find(key);
            if (row_it == mod_tim_rows_.end() || !registry.valid(row_it->second)) {
                continue;
            }
            const auto* tim = registry.try_get<EcsAppStaModTimComponent>(row_it->second);
            if (tim == nullptr || tim->runs == 0u) {
                continue;
            }
            std::sort(members.begin(), members.end(), [steady](uint32_t a, uint32_t b) {
                return steady->cells[a].sum_us > steady->cells[b].sum_us;
            });
            const size_t told = members.size() < STEADY_SYSTEMS_NAMED ? members.size() : STEADY_SYSTEMS_NAMED;
            std::string steady_list;
            for (size_t m = 0; m < told; ++m) {
                const SystemSteadyCell& cell = steady->cells[members[m]];
                steady_list += " ";
                steady_list += cell.info->name;
                steady_list += "=";
                steady_list += std::to_string(cell.sum_us / tim->runs);
                steady_list += "/";
                steady_list += std::to_string(cell.worst_us);
            }
            const SystemSteadyCell& lead = steady->cells[members[0]];
            log::info("[App] unit steady {}@{}: {} runs, {} us mean;{}", lead.info->source,
                      schedule_name(static_cast<Schedule>(lead.sched)), tim->runs, tim->time_us / tim->runs,
                      steady_list);
        }
    }

    // Invoke destroy callback (port of setOnDestroyCallback)
    if (on_destroy_callback_) {
        on_destroy_callback_();
        on_destroy_callback_ = nullptr;
    }

    // Run Finalization schedule
    run_schedule(Schedule::Finalization, 0.0f);

    // THE BALANCE OF THE PARALLEL PASS, once per App: why its runs ticked on the frame thread, and what the lanes took
    if (const auto* pass = registry.ctx().find<ParallelPass>(); pass != nullptr) {
        log::info("[App] parallel balance on {} lanes, on the frame thread: alone by code {} runs {} us, storage not "
                  "laid {} runs {} us, only member {} runs {} us, kept by the gate {} runs {} us",
                  pass->lane_count, pass->alone_code_runs, pass->alone_code_us, pass->alone_ready_runs,
                  pass->alone_ready_us, pass->single_runs, pass->single_us, pass->refused_runs, pass->refused_us);
        log::info("[App] parallel balance on {} lanes, on the lanes: {} levels {} runs, members {} us (worker lanes {} us "
                  "on a core of {} us) in {} us wall, hand-out cost {} us, {} us over the run",
                  pass->lane_count, pass->handed_levels, pass->handed_runs, pass->member_us, pass->member_cpu_us,
                  pass->member_lane_us, pass->handed_us, pass->dispatch_us, pass->dispatch_sum_us);
        // THE WAKES OF SLEEPING LANES (AC-AVT-ECS-0019): a level that found a lane asleep ran on the calling thread
        // alone until the first worker took an index; the first pass after the start meets such lanes
        const internal::LevelWakes wakes = pass->pool->wakes();
        const uint64_t wakes_taken = wakes.levels - wakes.untaken;
        log::info("[App] parallel balance, lane wakes: {} levels woke a sleeping lane, {} of them without an index a "
                  "worker took; the first worker took after {} us on average, {} us at worst, {} us in the first; "
                  "the wake calls stood {} us in all, {} us at worst, the longest woken level {} us",
                  wakes.levels, wakes.untaken,
                  wakes_taken != 0u ? wakes.delay_ns / wakes_taken / utils::NANOS_PER_MICRO : 0u,
                  wakes.worst_ns / utils::NANOS_PER_MICRO, wakes.first_ns / utils::NANOS_PER_MICRO,
                  wakes.notify_ns / utils::NANOS_PER_MICRO, wakes.notify_worst_ns / utils::NANOS_PER_MICRO,
                  wakes.level_worst_ns / utils::NANOS_PER_MICRO);
        // the slowest level and how its indices fell on the lanes (register P1240, AC-AVT-ECS-0019)
        const internal::LevelSlowest slow = pass->pool->slowest();
        log::info("[App] parallel balance, slowest level: {} us for {} indices, the calling thread took {}, one lane "
                  "took at most {}, {} worker lanes took one, the last of them started {} us after the begin",
                  slow.wall_ns / utils::NANOS_PER_MICRO, slow.count, slow.own, slow.most, slow.lanes_took,
                  slow.last_start_ns / utils::NANOS_PER_MICRO);
        log::info("[App] parallel balance, lane journal: {} structural changes applied at the level ends in {} us, "
                  "{} creates refused past the places laid for their systems",
                  pass->journal_entries, pass->journal_us, pass->births_refused);
        log::info("[App] parallel balance, lane journal parts: {} entities destroyed over every storage in {} levels "
                  "{} us, {} entities released without one {} us",
                  pass->journal_gone_entities, pass->journal_gone_levels, pass->journal_gone_us,
                  pass->journal_left_entities, pass->journal_left_us);
        log::info("[App] parallel balance, lane journal upkeep: {} us ordering the segments of the systems, {} us "
                  "emptying the kept sets",
                  pass->journal_order_ns / utils::NANOS_PER_MICRO, pass->journal_clear_ns / utils::NANOS_PER_MICRO);
        // the systems whose changes the level ends applied, the costliest first, one line each (B4356)
        ase::containers::Vector<LaneJournalShare> shares;
        shares.reserve(pass->journal_shares.size());
        for (const auto& [id, share] : pass->journal_shares) {
            (void)id;
            shares.push_back(share);
        }
        std::sort(shares.begin(), shares.end(), [](const LaneJournalShare& a, const LaneJournalShare& b) {
            const int64_t a_ns = a.apply_ns + a.destroy_ns;
            const int64_t b_ns = b.apply_ns + b.destroy_ns;
            return a_ns != b_ns ? a_ns > b_ns : a.changes > b.changes;
        });
        for (const LaneJournalShare& share : shares) {
            log::info("[App] parallel balance, lane journal of {}: {} us applied, {} us destroy by its part of the "
                      "entities, {} changes, {} emplaces, {} destroyed over every storage, {} released",
                      share.name, share.apply_ns / utils::NANOS_PER_MICRO, share.destroy_ns / utils::NANOS_PER_MICRO,
                      share.changes, share.emplaces, share.gone, share.left);
        }
        // the systems that ticked alone for an unlaid storage, the costliest first, one line each (B3956)
        ase::containers::Vector<std::pair<uint64_t, uint32_t>> unready;
        unready.reserve(pass->unready_us.size());
        for (const auto& [id, us] : pass->unready_us) {
            unready.push_back({us, id});
        }
        std::sort(unready.begin(), unready.end(),
                  [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        for (const auto& [us, id] : unready) {
            log::info("[App] parallel balance, storage not laid: {} {} us", pass->unready_names.at(id), us);
        }
        // the systems that ticked on the frame thread as the only member of their level, or that the gate kept there,
        // the costliest first, one line each (B3131)
        const std::pair<const ase::containers::HashMap<uint32_t, uint64_t>*, const char*> kept_kinds[] = {
            {&pass->single_per_us, "only member"}, {&pass->refused_per_us, "kept by the gate"}};
        for (const auto& [per_us, kind] : kept_kinds) {
            ase::containers::Vector<std::pair<uint64_t, uint32_t>> kept;
            kept.reserve(per_us->size());
            for (const auto& [id, us] : *per_us) {
                kept.push_back({us, id});
            }
            std::sort(kept.begin(), kept.end(),
                      [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            for (const auto& [us, id] : kept) {
                log::info("[App] parallel balance, {}: {} {} us", kind, pass->kept_names.at(id), us);
            }
        }
    }

    // Print shutdown sequence and call on_stop for each system
    internal::ShutdownConfig shutdown_config;
    shutdown_config.shutdown_delay_us = shutdown_delay_us_;
    // An embedded App draws no table and hands the logger its sinks back: the host lives on
    // after shutdown() and keeps logging (unloading the plugins, the next start).
    const bool host_owned = (lifecycle_ == APP_LIFE_HOST);
    // No table for an App without a system - the log line "[Shutdown] sequence entered
    // (0 systems)" still marks the entry into teardown.
    shutdown_config.render_terminal_table = !host_owned && system_registry_->total_count() > 0;
    shutdown_config.restore_log_sinks = host_owned;
    // After the LAST on_stop, before the log replay: the one point where no system runs and the
    // App still stands (set_on_stopped).
    if (on_stopped_callback_ != nullptr) {
        shutdown_config.after_all_stopped = &App::stopped_trampoline;
        shutdown_config.after_all_stopped_user = this;
    }
    internal::print_shutdown_sequence(*system_registry_, world_, shutdown_config);

    running_.store(false);
}

// Introspection API (port of systemRegistry.ts)

size_t App::system_count() const {
    return system_registry_->total_count();
}

uint64_t App::schedule_runs(Schedule schedule) const {
    return tick_scheduler_->runs(schedule);
}

float App::frame_time_max() const {
    return tick_scheduler_->max_frame_time();
}

const ase::containers::Vector<internal::SystemInfo>& App::system_infos() const {
    return system_registry_->infos();
}

const ase::containers::Vector<std::unique_ptr<System>>& App::systems_for(Schedule schedule) const {
    return system_registry_->systems_for(schedule);
}

void App::schedule_trampoline(void* user, Schedule schedule, float sched_dt) {
    static_cast<App*>(user)->run_schedule_measured(schedule, sched_dt);
}

void App::event_trampoline(void* user) {
    static_cast<App*>(user)->run_game_events();
}

void App::stopped_trampoline(void* user) {
    App* app = static_cast<App*>(user);
    app->on_stopped_callback_(*app);
}

void App::run_schedule_measured(Schedule schedule, float sched_dt) {
    // THE DISSEMINATION RUNS IN SLICES (PLAN_ASE_TICK T.7 point 2): see DissSliceRound above.
    if (schedule == Schedule::Dissemination || schedule == Schedule::Preservation ||
        schedule == Schedule::Observation) {
        DissSliceRound* round = slice_round(world_.registry(), lifecycle_ == APP_LIFE_HOST);
        if (round != nullptr) {
            // a round in flight is finished first: Preservation, Observation and the next Dissemination see it whole
            while (round->pending) {
                run_schedule(Schedule::Dissemination, round->dt);
            }
            if (schedule == Schedule::Dissemination) {
                const auto& systems = system_registry_->systems_for(Schedule::Dissemination);
                const auto& idx_map = system_registry_->infos_by_schedule();
                const auto idx_it = idx_map.find(Schedule::Dissemination);
                const auto& infos = system_registry_->infos();
                const size_t count = systems.size();
                ase::containers::Vector<uint32_t> units;
                units.reserve(count);
                for (size_t i = 0; i < count; ++i) {
                    const bool known = idx_it != idx_map.end() && i < idx_it->second.size();
                    units.push_back(known ? infos[idx_it->second[i]].mod_hash : 0u);
                }
                // run_after as places and the catalogued cost, read again when the systems of the schedule change
                if (round->deps_of != count) {
                    round->deps_of = count;
                    round->deps.clear();
                    round->deps.resize(count);
                    round->weight_us.assign(count, 1.0);  // a system the catalogue holds no cost of weighs 1 us
                    std::unordered_map<std::string, uint32_t> place_of;
                    for (size_t i = 0; i < count; ++i) {
                        if (idx_it != idx_map.end() && i < idx_it->second.size()) {
                            place_of.emplace(infos[idx_it->second[i]].name, static_cast<uint32_t>(i));
                        }
                    }
                    const ParallelPass* pass = world_.registry().ctx().find<ParallelPass>();
                    for (size_t i = 0; i < count; ++i) {
                        if (idx_it == idx_map.end() || i >= idx_it->second.size()) {
                            continue;
                        }
                        // a system of a converted unit is chained by no run_after edge: nothing of the schedule reads
                        // what it writes plain, so no publish waits on it (ARCH_ASE_SCHEDULE 6.1a rule 11, P1105 B2)
                        if (pass != nullptr) {
                            const auto row = pass->rows.find(static_cast<uint32_t>(
                                entt::hashed_string::value(infos[idx_it->second[i]].name.c_str())));
                            if (row != pass->rows.end() && row->second->round_us > 0u) {
                                round->weight_us[i] = static_cast<double>(row->second->round_us);
                            }
                            if (row != pass->rows.end() && (row->second->flags & internal::ACCESS_CONVERTED) != 0u) {
                                continue;
                            }
                        }
                        for (const std::string& after : infos[idx_it->second[i]].run_after) {
                            const auto at = place_of.find(after);
                            if (at != place_of.end()) {
                                round->deps[i].push_back(at->second);
                            }
                        }
                    }
                }
                // THE UNIT OF THE PLAN IS A CHAIN, NOT A MODULE (register B3589, AC-AVT-ECS-0007). What has to run in
                // one pass is a calculation and the publish that reads it: systems of one module joined by run_after.
                // With the whole module as the unit the plan could cut nowhere, because the modules interleave over
                // the schedule (ase-phytomer stood on places 212 to 772); the adapter run 1797201395 laid 593 of 773
                // systems into one pass and 173 into the next, a pass of Dissemination once a second over the frame
                // budget. A chain holds the systems of one module that reach each other over run_after, so every
                // calculation stays with its publish while unrelated chains of the module take their own slice; the
                // order of the schedule and every run_after still hold in lay_slice_plan.
                ase::containers::Vector<double> cost(count, 0.0);
                ase::containers::Vector<double> took(count, 0.0);
                {
                    // The chains are those the sorter laid one behind the other (dependency_sorter.cpp, register
                    // B4402); a provider of more systems than there are slices joins none, its edges keep their
                    // order through deps (the raise loop of lay_slice_plan: plan[consumer] >= plan[provider]).
                    const ase::containers::Vector<uint32_t> chain_of = internal::run_after_chains(round->deps, units);
                    // A CHAIN WEIGHS THE CATALOGUED ROUND COST OF ITS OWN SYSTEMS (register B3973, B4413,
                    // AC-AVT-ADP-GODOT-0004): a share by the number of systems weighed a heavy calculation of few
                    // systems too light, and its slice ran over the frame budget. The cost is a number of the build
                    // (SystemAccessRow::round_us), never the time of the round before: weighed by that, a chain lay in
                    // slice 0 of one round and in a further one of the next because the machine was busy, and the same
                    // start state gave another new state (ARCH_ASE_SCHEDULE 6.1a rule 0). The time taken stands
                    // beside it in the log only.
                    const bool measured = round->taken_us.size() == count && round->taken_rounds > 0u;
                    ase::containers::Vector<double> chain_cost(count, 0.0);
                    ase::containers::Vector<double> chain_took(count, 0.0);
                    for (size_t i = 0; i < count; ++i) {
                        chain_cost[chain_of[i]] += round->weight_us[i];
                        chain_took[chain_of[i]] +=
                            measured ? round->taken_us[i] / static_cast<double>(round->taken_rounds) : 0.0;
                    }
                    for (size_t i = 0; i < count; ++i) {
                        cost[i] = chain_cost[chain_of[i]];
                        took[i] = chain_took[chain_of[i]];
                        units[i] = chain_of[i];
                    }
                }
                // THE FIRST ROUND COUNTED NO INTERVAL (register P1186, AC-AVT-ADP-GODOT-0004): the round is laid on the
                // first host tick and counts the passes from there, so the first Dissemination saw only the ticks since
                // the start (two in the adapter runs of 08:04 and 08:22, 225/769 systems in two slices, 769 in one
                // pass). Its passes say nothing of the interval; the length of its pass does, so it takes as many
                // slices as passes of that length fit into the interval (first_round_passes, P1422).
                round->slices = slices_of_round(round->serial == 0u ? first_round_passes(sched_dt, round->pass_s)
                                                                    : round->passes);
                round->shortest_s = round->pass_s;
                round->passes = 0u;  // the passes from here on are counted for the interval of the next round
                round->pass_s = 0.0f;
                lay_slice_plan(units, cost, round->deps, round->slices, round->plan);
                // the plan is named once per change (the systems of each slice, packed eight bits a slice) and after 2,
                // 4, 8 ... rounds, with the time each chain took since it was named last
                const bool due = round->serial >= 2u && (round->serial & (round->serial - 1u)) == 0u;
                uint64_t laid = 0u;
                ase::containers::Vector<uint32_t> sizes(DISSEMINATION_SLICES, 0u);
                for (size_t i = 0; i < round->plan.size(); ++i) {
                    sizes[round->plan[i]] += 1u;
                }
                for (uint32_t s = 0u; s < DISSEMINATION_SLICES; ++s) {
                    laid = (laid << 8u) | static_cast<uint64_t>(sizes[s] & 0xFFu);
                }
                if (laid != round->laid || due) {
                    round->laid = laid;
                    std::string named;
                    for (uint32_t s = 0u; s < DISSEMINATION_SLICES; ++s) {
                        named += (s == 0u ? "" : "/") + std::to_string(sizes[s]);
                    }
                    log::info("[App] Dissemination laid in {} slices over {} systems: {}; counted from the passes of "
                              "the interval, shortest {:.4f} s", round->slices, round->plan.size(), named,
                              round->shortest_s);
                    // THE UNITS OF THE PLAN (PLAN_ASE_TICK T.7 point 2): one line per unit with its places in the schedule,
                    // its slice, its catalogued cost and the time it took per round, so the interleave that holds the
                    // slices is named. A measurement only, named with the line above.
                    ase::containers::Vector<uint8_t> unit_named(count, 0u);
                    for (size_t i = 0; i < count; ++i) {
                        if (unit_named[i] != 0u) {
                            continue;
                        }
                        std::string places;
                        // THE SYSTEMS OF THE CHAIN BY NAME, IN THE ORDER OF THEIR PLACES (register P1285, PLAN_ASE_
                        // VIVARIUM_PREP_LOADER 4.6): the round cost of the catalogue is laid from a run
                        // (data/probes/diss_round_cost_1512.py), and a probe that named the places by sorting the
                        // registrations anew lost every chain its sort laid otherwise (78 edges of ase-gis in the
                        // adapter run 1797931206); the line names what it measured
                        std::string names;
                        size_t first_place = i;
                        size_t last_place = i;
                        uint32_t members = 0u;
                        for (size_t j = i; j < count; ++j) {
                            if (units[j] != units[i]) {
                                continue;
                            }
                            unit_named[j] = 1u;
                            last_place = j;
                            ++members;
                            places += (members == 1u ? "" : ",") + std::to_string(j);
                            const bool named_place = idx_it != idx_map.end() && j < idx_it->second.size();
                            names += (members == 1u ? "" : ",") +
                                     (named_place ? infos[idx_it->second[j]].name : std::string("?"));
                        }
                        const bool known = idx_it != idx_map.end() && first_place < idx_it->second.size();
                        log::info("[App] Dissemination unit {} places {}..{} systems {} slice {} cost {:.1f} us at {} "
                                  "took {:.1f} us names {}",
                                   known ? infos[idx_it->second[first_place]].source : std::string("?"), first_place,
                                   last_place, members, round->plan[first_place], cost[first_place], places,
                                   took[first_place], names);
                    }
                    // MEASURED TIME TELLS WHEN THE CATALOGUE IS WRONG AND MOVES NOTHING (register B4413): the two sums
                    // per slice side by side; where they part, the catalogue is laid again from a run
                    // (gen_system_cadence.py --round-cost). A system the catalogue holds no cost of weighs 1 us and can
                    // pile up in a slice unseen, so the line names how many systems of each slice weigh no more. A system
                    // that runs in every slice (declare_sliced) weighs on each with its share of the round, and the time
                    // of a slice is the time its passes took, both free of the slice its chain lies in.
                    if (round->taken_rounds > 0u && round->slice_us.size() == DISSEMINATION_SLICES) {
                        ase::containers::Vector<double> slice_cost(DISSEMINATION_SLICES, 0.0);
                        ase::containers::Vector<uint32_t> slice_light(DISSEMINATION_SLICES, 0u);
                        for (size_t i = 0; i < count; ++i) {
                            slice_light[round->plan[i]] += round->weight_us[i] <= 1.0 ? 1u : 0u;
                            const bool every_slice =
                                idx_it != idx_map.end() && i < idx_it->second.size() &&
                                is_sliced(world_.registry(), infos[idx_it->second[i]].name.c_str());
                            if (!every_slice) {
                                slice_cost[round->plan[i]] += round->weight_us[i];
                                continue;
                            }
                            for (uint32_t s = 0u; s < round->slices; ++s) {
                                slice_cost[s] += round->weight_us[i] / static_cast<double>(round->slices);
                            }
                        }
                        std::string costs;
                        std::string times;
                        std::string lights;
                        for (uint32_t s = 0u; s < DISSEMINATION_SLICES; ++s) {
                            costs += (s == 0u ? "" : "/") + std::to_string(static_cast<uint64_t>(slice_cost[s]));
                            const double slice_took = round->slice_us[s] / static_cast<double>(round->taken_rounds);
                            times += (s == 0u ? "" : "/") + std::to_string(static_cast<uint64_t>(slice_took));
                            lights += (s == 0u ? "" : "/") + std::to_string(slice_light[s]);
                        }
                        log::info("[App] Dissemination slices took {} us per round over {} rounds, laid by the "
                                  "catalogued {} us; systems weighing 1 us: {}", times, round->taken_rounds, costs,
                                  lights);
                    }
                    round->taken_us.assign(count, 0.0);
                    round->slice_us.assign(DISSEMINATION_SLICES, 0.0);
                    round->taken_rounds = 0u;
                }
                round->dt = sched_dt;
                round->next = 0u;
                round->started_tick = tick_scheduler_->runs(Schedule::Conclusion);
                ++round->serial;
                round->pending = true;
                run_schedule(Schedule::Dissemination, sched_dt);
                return;
            }
        }
    }
    if (schedule == Schedule::Dynamics) {
        // Only the orchestrator brackets a schedule execution: the measured
        // Dynamics wall time feeds the kernel stats EMA and the region-load
        // attribution chain via the EcsAppStaTimComponent singleton.
        const int64_t sim_begin = utils::monotonic_nanos();
        run_schedule(schedule, sched_dt);
        const float sim_ms = static_cast<float>(utils::monotonic_nanos() - sim_begin) /
                             static_cast<float>(utils::NANOS_PER_MILLI);

        auto& registry = world_.registry();
        auto timing_view = registry.view<EcsAppStaTimComponent>();
        // A first timing row needs a place of the live room (the guard of the module time rows below): without one
        // the measurement of this pass is not kept, and the first pass with room lays the row.
        if (timing_view.begin() == timing_view.end() &&
            static_cast<uint32_t>(registry.storage<Entity>().free_list()) >=
                static_cast<uint32_t>(entt::entt_traits<Entity>::entity_mask)) {
            return;
        }
        const Entity timing_entity =
            (timing_view.begin() != timing_view.end()) ? *timing_view.begin()
                                                       : registry.create();
        auto& timing = registry.get_or_emplace<EcsAppStaTimComponent>(timing_entity);
        timing.dynamics_time_ms = sim_ms;
        timing.dynamics_runs++;
        return;
    }
    run_schedule(schedule, sched_dt);
}

void App::run_game_events() {
    // THE NEXT SLICE OF A DISSEMINATION ROUND (PLAN_ASE_TICK T.7 point 2): after the real-time tiers of this pass,
    // before its game-time events and Conclusion, where the Cyclic tier runs in a pass. The pass that began the round
    // ran its first slice already.
    if (DissSliceRound* round = slice_round(world_.registry(), lifecycle_ == APP_LIFE_HOST);
        round != nullptr && round->pending && round->started_tick != tick_scheduler_->runs(Schedule::Conclusion)) {
        run_schedule(Schedule::Dissemination, round->dt);
    }

    /**
     * THE CALENDAR DECIDES WHEN, THE ECS DECIDES HOW (ARCH_ASE_SCHEDULE section 6.3). The module
     * that computes the date creates one EcsAppReqSchdComponent per crossed boundary; this drain
     * runs between the real-time tiers and Conclusion, so whatever a game-time system writes, the
     * Conclusion of the same tick already sees.
     *
     * The storage is empty in every tick without a crossing; then this costs one size check.
     */
    auto& registry = world_.registry();
    if (registry.storage<EcsAppReqSchdComponent>().size() == 0u) {
        return;
    }

    /**
     * ORDER BY THE CROSSING, NOT BY THE ENTITY. When one tick lays a long span (a jump, a return
     * from the background), several boundaries fall into it - a dawn and the dusk after it, a new TUMBRAE and the season that starts
     * with it - and they fire in the order the calendar crossed them.
     */
    registry.sort<EcsAppReqSchdComponent>(
        [](const EcsAppReqSchdComponent& lhs, const EcsAppReqSchdComponent& rhs) {
            return lhs.sequence < rhs.sequence;
        });

    /**
     * TAKE ALL, DESTROY ALL, THEN RUN. The requests of this tick are taken out before the first
     * schedule runs: a game-time system that creates a request of its own (an event that opens
     * the next one) writes into a storage this loop no longer iterates, and its request fires in
     * the next tick instead of invalidating this iteration.
     */
    ase::containers::Vector<uint32_t> schedules;
    ase::containers::Vector<float> game_dts;
    ase::containers::Vector<Entity> taken;
    for (auto [entity, request] : registry.view<EcsAppReqSchdComponent>().each()) {
        schedules.push_back(request.schedule);
        game_dts.push_back(request.game_dt);
        taken.push_back(entity);
    }
    for (uint32_t i = 0; i < taken.size(); ++i) {
        registry.destroy(taken[i]);
    }

    const uint32_t first_value = static_cast<uint32_t>(Schedule::GameDawn);
    const uint32_t last_value = static_cast<uint32_t>(Schedule::Aevrix);
    for (uint32_t i = 0; i < schedules.size(); ++i) {
        /**
         * A REQUEST FOR A REAL-TIME SCHEDULE IS REFUSED. Its tier runs it already; a second run
         * in the same tick would apply its dt twice and no gate would notice.
         */
        if (schedules[i] < first_value || schedules[i] > last_value) {
            log::error(log::ERR::CAT::INPUT_REJECTED, "App", "run_game_events",
                       "request names no game-time schedule; only values from GameDawn to "
                       "Aevrix fire here");
            continue;
        }
        const Schedule schedule = static_cast<Schedule>(schedules[i]);
        run_schedule(schedule, game_dts[i]);
        tick_scheduler_->note_event_run(schedule);
    }
}

void App::tick(float dt) {
    /**
     * THE SIGNAL PICKUP STANDS IN tick(), NOT IN run(): tick() is the one point EVERY driver of
     * the App passes - the five tier mains through run(), and a test or a tool that calls tick()
     * directly as well - and the quit tag pickup below needs the registry every tick anyway.
     *
     * The view is empty when the watch is not armed; then this costs nothing.
     */
    auto& registry = world_.registry();
    auto watch_view = registry.view<EcsAppStaShtdComponent>();
    for (auto entity : watch_view) {
        if (shutdown_requested(static_cast<int>(watch_view.get<EcsAppStaShtdComponent>(entity).watch_fd))) {
            running_.store(false);
        }
    }

    /**
     * THE SECOND STOP SOURCE BESIDE THE SIGNAL: the quit tag. A system gets the registry and never
     * the App - so only an EVENT the tick picks up can end the process. Whoever is done above L1
     * (KernelCoreStopSystem in Schedule::Conclusion, in the same pass that removes
     * KernelCoreRunnTag) stamps EcsAppQuitReqTag; it is read here, for all five tiers alike. The
     * view is empty as long as nobody stops; then this costs nothing.
     */
    auto quit_view = registry.view<EcsAppQuitReqTag>();
    if (quit_view.begin() != quit_view.end()) {
        running_.store(false);
    }

    // THE PASSES OF THE INTERVAL say how many slices the next Dissemination round takes (slices_of_round, P1186)
    if (DissSliceRound* round = slice_round(registry, lifecycle_ == APP_LIFE_HOST);
        round != nullptr && dt > 0.0f) {
        round->passes += 1u;
        if (round->pass_s <= 0.0f || dt < round->pass_s) {
            round->pass_s = dt;
        }
    }

    // The callbacks are plain function pointers, so no lambda with a capture can stand here: the
    // App goes through them as the opaque user pointer and is recovered at the other end, the
    // same way as everywhere else in the tree.
    tick_scheduler_->tick(dt, &App::schedule_trampoline, &App::event_trampoline, this);

    /**
     * THE STATE OF THE KINETIC TIER GOES UPWARD AFTER EVERY TICK (PLAN_ASE_TICK T.4 point 4, AC-AVT-ECS-0009). The
     * tick scheduler is private to the App; its clock and the counters of its net go into two singletons, the same
     * seam as EcsAppStaTimComponent, so an embedding host reads them itself and keeps no counter of its own: the
     * handover stamps each finished state with kinetic_time_s, AC-AVT-KERNEL-0005 reads cap_hits.
     */
    auto tick_view = registry.view<EcsAppStaTickComponent>();
    // A first clock row needs a place of the live room (the guard of the module time rows below): without one the
    // state of this tick goes up with the first tick with room, the scheduler keeps counting meanwhile.
    if (tick_view.begin() == tick_view.end() && static_cast<uint32_t>(registry.storage<Entity>().free_list()) >=
                                                    static_cast<uint32_t>(entt::entt_traits<Entity>::entity_mask)) {
        return;
    }
    const Entity tick_entity = (tick_view.begin() != tick_view.end()) ? *tick_view.begin() : registry.create();
    auto& clock = registry.get_or_emplace<EcsAppStaTickComponent>(tick_entity);
    clock.kinetic_time_s = tick_scheduler_->kinetic_time_s();
    clock.kinetic_account_s = tick_scheduler_->kinetic_account_s();
    clock.kinetic_last_steps = tick_scheduler_->kinetic_last_steps();
    clock.ticks++;
    auto& net = registry.get_or_emplace<EcsAppStaNetComponent>(tick_entity);
    net.cap_hits = tick_scheduler_->cap_hits();
    net.span_dropped_s = tick_scheduler_->span_dropped_s();
}

void App::run() {
    /**
     * AN EMBEDDED APP MUST NOT RUN, ONLY BE TICKED. run() spins a loop of its own and ends with
     * _exit(0) - in the Vivarium client that would mean: Godot loses its loop, and at the first
     * stop the whole application vanishes without a single destructor. Refused without ending the
     * process and without touching the App: the host broke a contract, the App stays drivable
     * through startup/tick/shutdown unchanged.
     */
    if (lifecycle_ == APP_LIFE_HOST) {
        log::error(log::ERR::CAT::INPUT_REJECTED, "App", "run",
                   "host-owned App is driven through startup/tick/shutdown; run() would take "
                   "the loop and end the process");
        return;
    }

    startup();

    // A TIER SERVER SLICES ITS DISSEMINATION LIKE THE EMBEDDED HOST (PLAN_ASE_TICK T.7 point 2): the same rounds on
    // the World-Server and in the Vivarium client.
    world_.registry().ctx().emplace<DissSliceRound>().on = true;

    /**
     * PACED TO THE FRAME BAND RATE, NOT FREE-RUNNING - AND THIS IS THE ONE LOOP OF ALL FIVE TIERS.
     * The frame tier has interval = 0.0f in the ticker and runs in EVERY iteration - the loop rate
     * IS the frame band rate. A free-running loop would run the frame band as fast as its own work
     * allows (up to 1000 Hz instead of the 60 declared in schedule.hpp) and burn most of a core on
     * every node, idle just as under load; a loop with a constant dt would carry a time defect of
     * its own.
     *
     * schedule_hz(Schedule::Reception) is the SSOT of the rate: the 60.0f from schedule.hpp drives
     * the pace instead of being unused documentation. dt stays the MEASURED span, never a constant.
     *
     * ABSOLUTE DEADLINES, NOT A RELATIVE REMAINDER: a pacer that sleeps `budget - work` inherits
     * the wake-up latency of the scheduler as a fresh error in EVERY frame and drifts below the
     * nominal rate for good. sleep_until_nanos hands the deadline itself to the kernel; oversleeping
     * one frame shortens the sleep of the next by exactly the same amount - the long-term rate IS
     * the nominal rate. When a tick overruns its budget, the deadline is ANCHORED ANEW from now:
     * the next frame waits its full interval. The measured dt goes onto the accounts of
     * TickScheduler::tick (src/internal/tick_scheduler.cpp, PLAN_ASE_TICK T.2): the Kinetic tier
     * runs as many fixed steps of 1/30 s as whole steps lie on its account, at most
     * KINETIC_STEPS_MAX, never a substep and never the frame's dt; every slow tier runs as often as
     * whole intervals lie on its own account, each run with its interval as dt; a tick brings at
     * most KINETIC_SPAN_MAX onto an account and the rest stays there for the next tick. Conclusion
     * runs once per tick with the measured dt.
     */
    constexpr int64_t FrameIntervalNanos = static_cast<int64_t>(
        static_cast<float>(utils::NANOS_PER_SECOND) / schedule_hz(Schedule::Reception));

    int64_t next_deadline = utils::monotonic_nanos() + FrameIntervalNanos;

    while (running_.load()) {
        const int64_t now = utils::monotonic_nanos();
        const float frame_dt = static_cast<float>(now - last_frame_time_) /
                               static_cast<float>(utils::NANOS_PER_SECOND);
        last_frame_time_ = now;

        tick(frame_dt);

        const int64_t after = utils::monotonic_nanos();
        if (after < next_deadline) {
            ase::platform::sleep_until_nanos(static_cast<uint64_t>(next_deadline));
            next_deadline += FrameIntervalNanos;
        } else {
            next_deadline = after + FrameIntervalNanos;
        }
    }

    shutdown();

    /**
     * THE PROCESS ENDS HERE, AND BEFORE THE STACK DESTRUCTORS. `ARCH_ASE_REP_SRV.md` (section
     * "libdatachannel: _exit(0) after ECS shutdown") prescribes it for every server with
     * libdatachannel WebSockets: the rtc objects block on teardown in EVERY variant -
     * ws_->close(), forceClose(), reset() without close, connections_.clear() - because their
     * destructor waits for the close handshake and the thread join. A `return 0` runs right into
     * that and hangs; the OS cleans up the TCP sockets anyway.
     *
     * WHY THE LINE STANDS HERE AND NOT FIVE TIMES IN THE main.cpp: App::run() has EXACTLY FIVE
     * callers, the five tier mains, and each does nothing after it but `return 0;` - no test, no
     * tool, no client calls it. That makes this the one place where the rule holds for all
     * without repeating it five times.
     *
     * THE LOGGER IS CLOSED FIRST, because _exit skips its buffers as well. Without that the
     * shutdown lines would be lost in exactly the run whose end they are to prove - the same
     * signature (log ends in the middle of a tick, no stop line) by which a strangled tier cannot
     * be told from a cleanly ended one.
     *
     * ctx() STAYS UNCLEARED, and that is intent rather than omission: App::shutdown() runs the
     * on_stop of every system (KernelWbskConnSystem::on_stop calls clear_all()), but leaves the
     * WebSocketResourceManager standing in ctx(). Its destructor is exactly the blocking one this
     * line skips.
     */
    ase::log::shutdown();
    ::_exit(0);
}

namespace {

/**
 * THE END OF A PASS FOLDS ITS NOTE (register B4738, AC-AVT-ECS-0028): the lines of the costliest systems, the steady
 * share of every system run and the clear of the note belong to the end of the pass, not to the systems of one
 * schedule. run_schedule returns before its body when a schedule holds no system, so an App without a Conclusion
 * system never folded: the note grew for the life of the App and the steady book stayed empty (draft run 21:44:26,
 * 8 of 8 systems unnamed). Conclusion calls this with or without systems of its own.
 */
void fold_pass_note(Registry& registry) {
    auto* note = registry.ctx().find<PassSystemsNote>();
    if (note == nullptr) {
        return;
    }
    // the Conclusion run in flight up to this fold goes into its own pass (B4747); its rows after the fold do not
    note_schedule_rest(*note, static_cast<uint32_t>(Schedule::Conclusion));
    const uint64_t pass_wall_us =
        note->pass_begin_ns != 0
            ? static_cast<uint64_t>((utils::monotonic_nanos() - note->pass_begin_ns) / utils::NANOS_PER_MICRO)
            : 0u;
    const uint64_t between_us = pass_wall_us > note->sched_wall_us ? pass_wall_us - note->sched_wall_us : 0u;
    if (note->sum_us > PASS_SYSTEMS_NAMED_US) {
        ase::containers::Vector<size_t> order;
        order.reserve(note->us.size());
        for (size_t k = 0; k < note->us.size(); ++k) {
            order.push_back(k);
        }
        const size_t named = order.size() < PASS_SYSTEMS_NAMED ? order.size() : PASS_SYSTEMS_NAMED;
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(named), order.end(),
                          [note](size_t a, size_t b) { return note->us[a] > note->us[b]; });
        std::string named_list;
        for (size_t k = 0; k < named; ++k) {
            const size_t at = order[k];
            named_list += " ";
            named_list += note->info[at]->name;
            named_list += "@";
            named_list += schedule_name(static_cast<Schedule>(note->sched[at]));
            named_list += "=";
            named_list += std::to_string(note->us[at]);
            if (at < note->read.size() && note->read[at] != 0u) {
                // waiting beside computing: the window of the thread reading (SYSTEM_WAIT_NAMED_US)
                named_list += "(window " + std::to_string(note->win_us[at]) + " cpu " +
                              std::to_string(note->cpu_us[at]) + " off_core " + std::to_string(note->off_us[at]) +
                              " blocked " + std::to_string(note->vcsw[at]) + " preempted " +
                              std::to_string(note->ivcsw[at]) + " faults " + std::to_string(note->faults[at]) +
                              " major_faults " + std::to_string(note->majflt[at]) + ")";
            }
        }
        log::info("[App] pass systems: {} us over {} system runs; costliest{}", note->sum_us, note->us.size(),
                  named_list);
        // the frame around the systems of the same pass (register P1196, F2079)
        log::info("[App] pass frame: {} level(s) ran {} us from hand-out to join; level ends {} us: births {} "
                  "us, library ends {} us, lane journal {} us",
                  note->levels, note->level_run_us,
                  note->level_births_us + note->level_ends_us + note->level_journal_us, note->level_births_us,
                  note->level_ends_us, note->level_journal_us);
        log::info("[App] pass rest: {} us from the first schedule run to the fold over {} schedule run(s) of {} us; "
                  "{} us of them outside the levels and their ends, most in one run of {} ({} us); {} us between "
                  "the schedule runs",
                  pass_wall_us, note->sched_runs, note->sched_wall_us, note->sched_rest_us,
                  schedule_name(static_cast<Schedule>(note->rest_top_sched)), note->rest_top_us, between_us);
        log::info("[App] pass steps: lay states {} us, choose {} us, tick {} us, merge {} us, module rows {} us, settle "
                  "states {} us over the schedule runs of the pass",
                  note->step_lay_us, note->step_choose_us, note->step_tick_us, note->step_merge_us,
                  note->step_rows_us, note->step_settle_us);
        log::info("[App] pass tick parts: storages read anew {} us in {} reads, level plans {} us, systems ticked alone "
                  "{} us in {} runs, the costliest {} ({} us), of the tick of the pass",
                  note->tick_present_us, note->tick_present_reads, note->tick_plan_us, note->tick_alone_us,
                  note->tick_alone_runs, note->tick_alone_top != nullptr ? note->tick_alone_top : "none",
                  note->tick_alone_top_us);
        /* THE UNIT THAT ALONE HELD THE PASS (register B3845, AC-AVT-ADP-GODOT-0015): HubKrnlUnitLoadSystem keeps a
         * unit warming while its own pass time stands over the calm bound, and the line above names the costliest
         * systems of the whole pass only. In the adapter draft run 1797981896-2 ase-gis summed 21648 us in one frame
         * (15908 us of it in Dissemination) and none of its systems reached that line, so the start world never
         * loaded and nothing said which system of ase-gis held it. A unit whose systems sum more than the bound in
         * this pass names its own costliest systems here. */
        ase::containers::HashMap<std::string, uint64_t> unit_us;
        for (size_t k = 0; k < note->us.size(); ++k) {
            unit_us[note->info[k]->source] += note->us[k];
        }
        for (const auto& [unit, total_us] : unit_us) {
            if (total_us <= PASS_SYSTEMS_NAMED_US) {
                continue;
            }
            ase::containers::Vector<size_t> own;
            for (size_t k = 0; k < note->us.size(); ++k) {
                if (note->info[k]->source == unit) {
                    own.push_back(k);
                }
            }
            const size_t told = own.size() < PASS_SYSTEMS_NAMED ? own.size() : PASS_SYSTEMS_NAMED;
            std::partial_sort(own.begin(), own.begin() + static_cast<std::ptrdiff_t>(told), own.end(),
                              [note](size_t a, size_t b) { return note->us[a] > note->us[b]; });
            std::string own_list;
            for (size_t k = 0; k < told; ++k) {
                const size_t at = own[k];
                own_list += " ";
                own_list += note->info[at]->name;
                own_list += "@";
                own_list += schedule_name(static_cast<Schedule>(note->sched[at]));
                own_list += "=";
                own_list += std::to_string(note->us[at]);
            }
            log::info("[App] pass unit {}: {} us over {} system runs, bound {} us; costliest{}", unit, total_us,
                      own.size(), PASS_SYSTEMS_NAMED_US, own_list);
        }
    }
    // the steady share: every system run of the pass onto its cell, from the times noted above (B4738)
    auto& steady = registry.ctx().contains<SystemSteadyBook>() ? registry.ctx().get<SystemSteadyBook>()
                                                                : registry.ctx().emplace<SystemSteadyBook>();
    for (size_t k = 0; k < note->us.size(); ++k) {
        uint32_t& slot = steady.at[note->info[k]];
        if (slot == 0u) {
            steady.cells.push_back(SystemSteadyCell{note->info[k], note->sched[k], 0u, 0u});
            slot = static_cast<uint32_t>(steady.cells.size());
        }
        SystemSteadyCell& cell = steady.cells[slot - 1u];
        cell.sum_us += note->us[k];
        cell.worst_us = note->us[k] > cell.worst_us ? note->us[k] : cell.worst_us;
    }
    note->info.clear();
    note->sched.clear();
    note->us.clear();
    note->read.clear();
    note->win_us.clear();
    note->cpu_us.clear();
    note->off_us.clear();
    note->vcsw.clear();
    note->ivcsw.clear();
    note->faults.clear();
    note->majflt.clear();
    note->sum_us = 0u;
    note->level_run_us = 0u;
    note->level_births_us = 0u;
    note->level_ends_us = 0u;
    note->level_journal_us = 0u;
    note->levels = 0u;
    note->pass_begin_ns = 0;
    note->run_levels_base_us = 0u;
    note->sched_wall_us = 0u;
    note->sched_rest_us = 0u;
    note->rest_top_us = 0u;
    note->rest_top_sched = 0u;
    note->sched_runs = 0u;
    note->step_lay_us = 0u;
    note->step_choose_us = 0u;
    note->step_tick_us = 0u;
    note->step_merge_us = 0u;
    note->step_rows_us = 0u;
    note->step_settle_us = 0u;
    note->tick_present_us = 0u;
    note->tick_present_reads = 0u;
    note->tick_plan_us = 0u;
    note->tick_alone_us = 0u;
    note->tick_alone_runs = 0u;
    note->tick_alone_top_us = 0u;
    note->tick_alone_top = nullptr;
}

}  // namespace

void App::run_schedule(Schedule schedule, float dt) {
    const int64_t run_entry_ns = utils::monotonic_nanos();  // the rest of this run outside the levels (B4747)
    auto& systems = system_registry_->systems_for(schedule);
    // A SLICED DISSEMINATION (PLAN_ASE_TICK T.7 point 2): while a round is in flight, this run takes the systems of
    // its slice next and then moves the round on; a system beyond the plan (registered during the round) runs with
    // the last slice, so it still runs once in the round.
    DissSliceRound* slice = nullptr;
    if (schedule == Schedule::Dissemination) {
        slice = world_.registry().ctx().find<DissSliceRound>();
        if (slice != nullptr && !(slice->on && slice->pending)) {
            slice = nullptr;
        }
    }
    if (slice != nullptr) {
        slice->filtered = true;
    }
    struct SliceDone {
        DissSliceRound* round;
        ~SliceDone() {
            if (round != nullptr) {
                round->filtered = false;
                round->next += 1u;
                if (round->next >= round->slices) {
                    round->pending = false;
                    // the round is whole: its time per system joins what the next naming of the plan tells
                    if (round->taken_us.size() != round->round_us.size()) {
                        round->taken_us.assign(round->round_us.size(), 0.0);
                        round->taken_rounds = 0u;
                    }
                    for (size_t place = 0; place < round->round_us.size(); ++place) {
                        round->taken_us[place] += round->round_us[place];
                    }
                    round->taken_rounds += 1u;
                    round->round_us.assign(round->round_us.size(), 0.0);
                }
            }
        }
    } slice_done{slice};
    if (systems.empty()) {
        if (schedule == Schedule::Conclusion) {
            fold_pass_note(world_.registry());
        }
        return;
    }
    // THE NEW STATE OF THE KEPT TYPES IS LAID AFTER THE RUN (pass_state.hpp, rule 2): every system of this run read the
    // state the run began with; on every way out of the run the owners' new state goes into its types, on the lanes
    // every type written to its new state stands with both storages before the run (P1105 B1, rule 1 and rule 8)
    const int64_t lay_begin_ns = utils::monotonic_nanos();  // the step clocks of this run (B4749)
    lay_announced_pass_states(world_.registry());
    const uint64_t lay_us = micros_since(lay_begin_ns);
    struct PassStateDone {
        Registry& registry;
        PassSystemsNote* note;  // laid once the note of the pass is looked up below
        ~PassStateDone() {
            const int64_t settle_begin_ns = utils::monotonic_nanos();
            settle_pass_states(registry);
            if (note != nullptr) {
                note->step_settle_us += micros_since(settle_begin_ns);
            }
        }
    } pass_state_done{world_.registry(), nullptr};

    /**
     * M-B module axis (PLAN_ASE_COMPUTE_MOD_AXIS.md T3): bracket every system
     * tick and roll the wall time up per source module. The info indices run
     * in lockstep with the systems vector (reorder_schedule permutes both), so
     * the registration-time (mod_hash, grp_id) attribution is O(1) per system.
     */
    const auto& idx_map = system_registry_->infos_by_schedule();
    auto idx_it = idx_map.find(schedule);
    const auto& infos = system_registry_->infos();

    /**
     * REGION DOMAIN GATE: a node without a region of its own simulates NOTHING - the default of
     * every module and plugin is the SIMULATION plane, and it is held without coverage; only the
     * infrastructure declared in the manifest (APP_PLANE_KERN) always ticks. The gate sits HERE
     * and only here: per system the plane stamped at registration decides (SystemInfo.plane,
     * declared from module.toml `plane` BEFORE loading) - not one system body carries a check of
     * its own, and new modules inherit the default without any entry.
     *
     * The gate is LIVE only where the kernel of the process stamped the EcsAppRgnGateTag anchor
     * (Tier::World - the compute layer); on every other tier the loop is byte-identical to the
     * state without a gate. Coverage is the RegionRect seam row (L0 POD) of the assignment
     * receiver - the SPACE axis and only it: project or tenant filters would be the forbidden silo
     * model (ARCH_ASE_TOPOLOGY.md).
     *
     * Lifecycle schedules (Initialization/Configuration/Termination/Finalization) run for held
     * modules too: manager birth and teardown stay intact, only the running work is held.
     */
    bool region_hold = false;
    if (world_.registry().storage<EcsAppRgnGateTag>().size() > 0u) {
        const size_t rect_rows = world_.registry().storage<types::RegionRect>().size();
        const int hold_state = (rect_rows == 0u) ? 1 : 0;
        if (hold_state != region_hold_state_) {
            region_hold_state_ = hold_state;
            if (hold_state == 1) {
                log::info("[App] no owned RegionRect rows - SIMULATION plane held "
                          "(lifecycle schedules excepted, KERN infrastructure keeps running)");
            } else {
                log::info("[App] region coverage present ({} RegionRect row(s)) - "
                          "SIMULATION plane running",
                          rect_rows);
            }
        }
        region_hold = (hold_state == 1) && !is_lifecycle_schedule(schedule);
    }

    ase::containers::Vector<uint32_t> pass_hash;
    ase::containers::Vector<uint32_t> pass_grp;
    ase::containers::Vector<uint64_t> pass_us;
    ase::containers::Vector<uint64_t> pass_born;
    ase::containers::Vector<uint64_t> pass_gone;
    ase::containers::Vector<uint64_t> pass_top_us;                    // the longest system run of the module in this pass
    ase::containers::Vector<const internal::SystemInfo*> pass_top;   // the system that ran it
    ase::containers::Vector<uint64_t> pass_next_us;                   // the second longest system run of the module
    ase::containers::Vector<const internal::SystemInfo*> pass_next;  // the system that ran it
    ase::containers::Vector<uint32_t> pass_runs;                      // the systems of the module that ticked
    ase::containers::Vector<uint64_t> pass_pools;                     // the storages its systems laid in this pass

    /**
     * ENTITY SPACE BRACKET (PLAN_ASE_VIVARIUM_PHASE_12_PERF, P1): the registry aborts once its live
     * entities reach the 20-bit entity space, and the abort names no unit. The live count is read
     * right before and right after every tick - the entity storage's free_list(), the live part in
     * front of the released slots; size() is the high-water mark and never shrinks. The reads stand
     * OUTSIDE the time bracket, so time_us measures the tick alone as before.
     */
    auto& live = world_.registry().storage<Registry::entity_type>();
    // THE NOTE OF THE PASS IS LOOKED UP ONCE PER RUN (PLAN_ASE_TICK T.7 point 3, AC-AVT-ADP-GODOT-0004): two lookups of
    // the context map per system run were 4800 lookups in a pass of 2400 runs. The note lives on the heap of the
    // context (larger than its inline buffer), so the reference stands while a system lays a context entry of its own.
    auto& pass_note = world_.registry().ctx().contains<PassSystemsNote>()
                          ? world_.registry().ctx().get<PassSystemsNote>()
                          : world_.registry().ctx().emplace<PassSystemsNote>();
    // an outer run opens its rest; a run inside a running schedule leaves the outer one open (B4747)
    const bool outer_run = pass_note.run_begin_ns == 0;
    if (outer_run) {
        pass_note.run_begin_ns = run_entry_ns;
        pass_note.run_levels_base_us = level_frame_us(pass_note);
    }
    if (pass_note.pass_begin_ns == 0) {
        pass_note.pass_begin_ns = run_entry_ns;
    }
    pass_note.step_lay_us += lay_us;
    pass_state_done.note = &pass_note;
    const int64_t choose_begin_ns = utils::monotonic_nanos();
    ParallelPass& parallel = parallel_pass(world_.registry());

    /**
     * CHOOSE (F2079): the runs of this schedule and their dt, on the calling thread and in serial order, before any of
     * them ticks. The gates read nothing a system of this run writes: enabled, the slice plan, the region gate, and the
     * run condition, whose predicates read only their own counters (run_condition.hpp).
     */
    ase::containers::Vector<SystemRun> runs;
    runs.reserve(systems.size());
    for (size_t i = 0; i < systems.size(); ++i) {
        auto& system = systems[i];
        if (!system || !system->enabled()) {
            continue;
        }
        // A SLICED SYSTEM (declare_sliced, PLAN_ASE_TICK T.7 point 2) runs in every slice of the round at its place in
        // the schedule and takes one part of its set per call; every other system runs in the slice of its unit.
        const bool is_sliced_sys = schedule == Schedule::Dissemination && is_sliced(world_.registry(), system->name());
        const bool sliced_call = slice != nullptr && slice->filtered && is_sliced_sys;
        if (slice != nullptr && slice->filtered && !sliced_call) {
            const uint32_t of = i < slice->plan.size() ? slice->plan[i] : slice->slices - 1u;
            if (of != slice->next) {
                continue;
            }
        }
        const internal::SystemInfo* gate_info = nullptr;
        if (idx_it != idx_map.end() && i < idx_it->second.size()) {
            gate_info = &infos[idx_it->second[i]];
        }
        if (region_hold && gate_info != nullptr && gate_info->plane == APP_PLANE_SIM) {
            continue;  // held plane: no coverage, no work - the gate, not the system, decides
        }
        // RUN CONDITION (ARCH_ASE_SCHEDULE section 4, run_condition.hpp): a system held back in this run keeps its
        // dt owed and gets the sum in the run it ticks in, so a cadence between two tiers never loses time.
        float run_dt = dt;
        if (sliced_call && slice->next > 0u) {
            // the run condition was asked once for the round, in its first slice; the dt of the tier stays the dt
            if (i >= slice->admitted.size() || slice->admitted[i] == 0u) {
                continue;
            }
        } else {
            const bool admitted = admit_run(world_.registry(), *system, dt, run_dt);
            if (sliced_call) {
                if (slice->admitted.size() < systems.size()) {
                    slice->admitted.resize(systems.size(), 0u);
                }
                slice->admitted[i] = admitted ? 1u : 0u;
            }
            if (!admitted) {
                continue;
            }
        }
        SystemRun run;
        run.system = system.get();
        run.info = gate_info;
        run.index = static_cast<uint32_t>(i);
        run.dt = run_dt;
        if (is_sliced_sys) {
            run.cursor = true;
            run.cursor_slice = sliced_call ? slice->next : 0u;
            run.cursor_slices = sliced_call ? slice->slices : 1u;
        }
        runs.push_back(run);
    }

    // TICK: alone in serial order on one lane, level by level on more (tick_runs). The storage bracket (B2796) and the
    // live count bracket stand around every run that ticks alone and around every level that ticks side by side.
    pass_note.step_choose_us += micros_since(choose_begin_ns);
    const int64_t tick_begin_ns = utils::monotonic_nanos();
    const uint64_t present_us_before = parallel.present_us;
    const uint64_t present_reads_before = parallel.present_reads;
    const uint64_t plan_us_before = parallel.plan_us;
    const uint64_t alone_us_before = parallel.alone_us;
    const uint64_t alone_runs_before = parallel.alone_runs;
    parallel.alone_top_us = 0u;
    parallel.alone_top = nullptr;
    tick_runs(world_.registry(), live, parallel, schedule, systems,
              idx_it != idx_map.end() ? &idx_it->second : nullptr, infos, runs);
    pass_note.step_tick_us += micros_since(tick_begin_ns);
    pass_note.tick_present_us += parallel.present_us - present_us_before;
    pass_note.tick_present_reads += parallel.present_reads - present_reads_before;
    pass_note.tick_plan_us += parallel.plan_us - plan_us_before;
    pass_note.tick_alone_us += parallel.alone_us - alone_us_before;
    pass_note.tick_alone_runs += parallel.alone_runs - alone_runs_before;
    if (parallel.alone_top != nullptr && parallel.alone_top_us > pass_note.tick_alone_top_us) {
        pass_note.tick_alone_top_us = parallel.alone_top_us;
        pass_note.tick_alone_top = parallel.alone_top;
    }
    const int64_t merge_begin_ns = utils::monotonic_nanos();
    // the time of this slice, by place, into the round in flight (B3973)
    if (slice != nullptr) {
        if (slice->round_us.size() != systems.size()) {
            slice->round_us.assign(systems.size(), 0.0);
            slice->taken_us.clear();
            slice->slice_us.assign(DISSEMINATION_SLICES, 0.0);
            slice->taken_rounds = 0u;
        }
        double ran_us = 0.0;
        for (const SystemRun& run : runs) {
            ran_us += static_cast<double>(run.us);
            if (run.index < slice->round_us.size()) {
                slice->round_us[run.index] += static_cast<double>(run.us);
            }
        }
        if (slice->next < slice->slice_us.size()) {
            slice->slice_us[slice->next] += ran_us;
        }
    }

    // MERGE: the measurement of every run onto the rows of the pass, in serial order, as the serial loop wrote them.
    for (const SystemRun& run : runs) {
        if (run.info == nullptr) {
            continue;  // lockstep info missing (never expected) - it ticked, attribution skipped
        }
        const internal::SystemInfo& info = *run.info;
        const uint64_t sys_us = run.us;
        const bool slow_run = run.slow;
        const ThreadReading& window = run.window;
        const uint64_t sys_born = run.born;
        const uint64_t sys_gone = run.gone;
        const uint64_t sys_pools = run.pools;
        pass_note.info.push_back(&info);
        pass_note.sched.push_back(static_cast<uint32_t>(schedule));
        pass_note.us.push_back(sys_us);
        pass_note.sum_us += sys_us;
        const uint64_t window_us = static_cast<uint64_t>(window.wall_ns / utils::NANOS_PER_MICRO);
        pass_note.read.push_back(slow_run ? 1u : 0u);
        pass_note.win_us.push_back(window_us);
        pass_note.cpu_us.push_back(window.cpu_us);
        pass_note.off_us.push_back(window_us > window.cpu_us ? window_us - window.cpu_us : 0u);
        pass_note.vcsw.push_back(window.vcsw);
        pass_note.ivcsw.push_back(window.ivcsw);
        pass_note.faults.push_back(window.faults);
        pass_note.majflt.push_back(window.majflt);
        bool merged = false;
        for (size_t p = 0; p < pass_hash.size(); ++p) {
            if (pass_hash[p] == info.mod_hash) {
                pass_us[p] += sys_us;
                pass_born[p] += sys_born;
                pass_gone[p] += sys_gone;
                pass_runs[p] += 1u;
                pass_pools[p] += sys_pools;
                if (sys_us > pass_top_us[p]) {
                    pass_next_us[p] = pass_top_us[p];
                    pass_next[p] = pass_top[p];
                    pass_top_us[p] = sys_us;
                    pass_top[p] = &info;
                } else if (sys_us > pass_next_us[p]) {
                    pass_next_us[p] = sys_us;
                    pass_next[p] = &info;
                }
                merged = true;
                break;
            }
        }
        if (!merged) {
            pass_hash.push_back(info.mod_hash);
            pass_grp.push_back(info.grp_id);
            pass_us.push_back(sys_us);
            pass_born.push_back(sys_born);
            pass_gone.push_back(sys_gone);
            pass_top_us.push_back(sys_us);
            pass_top.push_back(&info);
            pass_next_us.push_back(0u);
            pass_next.push_back(nullptr);
            pass_runs.push_back(1u);
            pass_pools.push_back(sys_pools);
        }
    }

    /**
     * THE BATCH OF CONCLUSION (P0805, AC-AVT-ECS-0007): every cleanup system of Conclusion hands its marked entities
     * to ecs::destroy_defer, and they go here, after the last system of the pass and in the same pass, in one walk
     * over the storages instead of one walk per cleanup system (destroy_defer.hpp names the measurement).
     */
    /**
     * THE BATCH HAS A ROW OF ITS OWN (B2956, AC-AVT-ECS-0007): it runs after every bracket of the pass, so the budget
     * run counted its time outside every unit (pass 69 of the run of 2026-12-09 23:14 stood 5 ms outside every unit).
     * Its time and the entities it destroyed go onto the row of ase-ecs@Conclusion, the unit that runs it; the row
     * carries no system, and its own line below names the batch when its longest run rises.
     */
    if (schedule == Schedule::Conclusion) {
        const int64_t batch_begin = utils::monotonic_nanos();
        const std::size_t batch_gone = destroy_deferred(world_.registry());
        const uint64_t batch_us =
            static_cast<uint64_t>((utils::monotonic_nanos() - batch_begin) / utils::NANOS_PER_MICRO);
        pass_hash.push_back(static_cast<uint32_t>(entt::hashed_string::value("ase-ecs")));
        pass_grp.push_back(0u);
        pass_us.push_back(batch_us);
        pass_born.push_back(0u);
        pass_gone.push_back(static_cast<uint64_t>(batch_gone));
        pass_top_us.push_back(batch_us);
        pass_top.push_back(nullptr);
        pass_next_us.push_back(0u);
        pass_next.push_back(nullptr);
        pass_runs.push_back(1u);
        pass_pools.push_back(0u);
    }

    pass_note.step_merge_us += micros_since(merge_begin_ns);
    if (schedule == Schedule::Conclusion) {
        fold_pass_note(world_.registry());
    }
    const int64_t rows_begin_ns = utils::monotonic_nanos();

    /**
     * Upsert one EcsAppStaModTimComponent row per touched (module, schedule).
     * Running totals only ever grow (dlt_count/dlt_seen cursor discipline);
     * consumers difference against their own cursors. The entity totals stand on
     * the same row entity (EcsAppStaModEntComponent). The row-creating
     * registry.create() below runs after every system of the pass, outside every
     * bracket, so a row is never counted as a module's growth.
     */
    auto& registry = world_.registry();
    const uint32_t sched_id = static_cast<uint32_t>(schedule);
    /**
     * A ROW IS LAID ONLY WHERE THE ENTITY SPACE HAS ROOM (ARCH_ASE_HUB section 2a, register F1582): at the entity
     * mask of EnTT, create() aborts the process (entity_at, storage.hpp:960), measured 2026-12-02 in
     * ase-adp-godot-prune-test, where the growing units had filled the space and this row was the create that hit
     * the mask. Like hub::set and hub::row_create, the row is refused while the living entities stand at the mask,
     * and what stands stays; the refused key is kept as null, so the warning names it once and the next pass with
     * room lays it. The attribution of a pass without its row is not summed.
     */
    const auto alive = static_cast<uint32_t>(registry.storage<Entity>().free_list());
    const bool room = alive < static_cast<uint32_t>(entt::entt_traits<Entity>::entity_mask);
    const DissSliceRound* slicing =
        schedule == Schedule::Dissemination ? slice_round(registry, lifecycle_ == APP_LIFE_HOST) : nullptr;
    for (size_t p = 0; p < pass_hash.size(); ++p) {
        const uint64_t key = (static_cast<uint64_t>(pass_hash[p]) << 32) | sched_id;
        auto row_it = mod_tim_rows_.find(key);
        if (row_it == mod_tim_rows_.end() || !registry.valid(row_it->second)) {
            if (!room) {
                if (row_it == mod_tim_rows_.end()) {
                    log::warn(log::WRN::CAT::CAPACITY_REACHED, "App", "mod_tim_row", static_cast<float>(alive),
                              static_cast<float>(entt::entt_traits<Entity>::entity_mask));
                    mod_tim_rows_[key] = Entity{entt::null};
                }
                continue;
            }
            mod_tim_rows_[key] = registry.create();
            row_it = mod_tim_rows_.find(key);
            // THE FIRST RUN NAMES THE STORAGES IT LAID (B2796, AC-AVT-ECS-0007): the row is laid at the first run of
            // the module in this schedule, so this line stands once per module and schedule and names what the
            // first run paid beyond its steady work.
            log::info("[App] first run of {}@{}: {} storages laid over {} systems, {} us",
                      pass_top[p] != nullptr ? pass_top[p]->source : "ase-ecs", schedule_name(schedule), pass_pools[p],
                      pass_runs[p], pass_us[p]);
        }
        auto& tim = registry.get_or_emplace<EcsAppStaModTimComponent>(row_it->second);
        tim.mod_hash = pass_hash[p];
        tim.grp_id = pass_grp[p];
        tim.sched_id = sched_id;
        tim.time_us += pass_us[p];
        tim.runs++;
        // one round per Dissemination round the unit ran in, however many of its slices it ran in (B3973)
        auto& rnd = registry.get_or_emplace<EcsAppStaModRndComponent>(row_it->second);
        const uint64_t round_of = slicing != nullptr ? slicing->serial : tim.runs;
        if (rnd.round_mark != round_of) {
            rnd.round_mark = round_of;
            rnd.rounds++;
        }
        // THE SLOWEST SYSTEM IS NAMED WHEN IT RISES (register B2579, AC-AVT-ECS-0007): the budget run names only
        // unit@schedule; this line names the system inside it. Only a new longest run of the module in this
        // schedule writes it, so a steady tick adds no line. The line names the second longest run and the sum of
        // the unit over its ticking systems as well (B2618, AC-AVT-ECS-0007 Kinetic): terrain@Dynamics summed 382 us
        // over its systems in pass 2 of the budget run of 2026-12-07 20:27 while the longest named ran 38 us.
        auto& peak = registry.get_or_emplace<EcsAppStaModPeakComponent>(row_it->second);
        if (pass_top_us[p] > peak.top_peak_us && pass_top[p] != nullptr) {
            peak.top_peak_us = pass_top_us[p];
            log::info("[App] slowest system of {}@{} rose: {} ran {} us; next {} ran {} us; {} us over {} systems",
                      pass_top[p]->source, schedule_name(schedule), pass_top[p]->name, pass_top_us[p],
                      pass_next[p] != nullptr ? pass_next[p]->name : "none", pass_next_us[p], pass_us[p],
                      pass_runs[p]);
        } else if (pass_top_us[p] > peak.top_peak_us) {
            peak.top_peak_us = pass_top_us[p];
            log::info("[App] deferred destroy of {} rose: {} entities in {} us", schedule_name(schedule),
                      pass_gone[p], pass_top_us[p]);
        }
        auto& ent =registry.get_or_emplace<EcsAppStaModEntComponent>(row_it->second);
        ent.born += pass_born[p];
        ent.gone += pass_gone[p];
    }
    pass_note.step_rows_us += micros_since(rows_begin_ns);
    // the outer run closes its rest; the fold of Conclusion closed it already (B4747)
    if (outer_run) {
        note_schedule_rest(pass_note, sched_id);
    }
}

}  // namespace ase::ecs
