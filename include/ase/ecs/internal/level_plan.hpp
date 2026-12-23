#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        level_plan.hpp
 * @brief       LevelPlan - the levels of one schedule: systems of a level share no write, and keep the serial result
 * @description F2079 (05-TASKREGISTER lines 786-792): the systems of one schedule stand in their serial order (the
 *              Kahn order of dependency_sorter over the run_after edges). Two systems conflict when one writes a
 *              storage or context entry the other reads or writes, when one writes the hub and the other reads or
 *              writes it (every hub writer is one conflict class), or when one of them must run alone (no access row,
 *              an access its code shows that no set can name, or a run condition: run_if binds it in the
 *              RunConditionTable of the context, and the system ticks with the dt its condition owed it, so it keeps
 *              a level of its own and its serial place among every other system). The
 *              level of a system is one above the highest level of every earlier system it conflicts with or must
 *              run after; so two systems of one level never conflict, and every pair that conflicts keeps its serial
 *              order: the parallel pass computes what the serial pass computes. The plan is built once per set of
 *              systems of a schedule and read by App::run_schedule. Included by app.cpp only.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation/algorithm
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-17
 * @modified    2026-12-17
 * @version     00.01.14.00001 [init]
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

#include <ase/ecs/internal/system_access.hpp>

#include <ase/containers/vector.hpp>

#include <cstdint>

namespace ase::ecs::internal {

/** What the plan knows of one system of the schedule, in serial order. */
struct LevelPlanInput {
    uint32_t name = 0u;                      // FNV-1a of the system's name()
    const SystemAccessRow* row = nullptr;    // its generated access row; none: it runs alone
    bool conditioned = false;                // it has a run condition: it runs alone
    ase::containers::Vector<uint32_t> after; // FNV-1a of the names it must run after (run_after)
};

/** The sets of one system as sorted hashes, and whether it runs alone. */
struct LevelPlanSets {
    ase::containers::Vector<uint32_t> reads;
    ase::containers::Vector<uint32_t> writes;
    ase::containers::Vector<uint32_t> ctx_reads;
    ase::containers::Vector<uint32_t> ctx_writes;
    ase::containers::Vector<uint32_t> hub_reads;   // hub keys and row kinds read (F2079 point 4)
    ase::containers::Vector<uint32_t> hub_writes;  // hub keys and row kinds written
    bool alone = true;
    bool hub_read = false;
    bool hub_write = false;
    bool hub_read_open = false;   // it reads a hub key its code does not name
    bool hub_write_open = false;  // it writes a hub key its code does not name
    bool creates = false;  // it creates entities: the live count a level gains belongs to it
    // the entity storage "<entity>", taken out of reads and writes: a read asks it (valid, current), a write grows it
    // (create) or empties it (clear); App::run_schedule lays free places before a level, so a creator recycles them
    bool entity_read = false;
    bool entity_write = false;
};

struct LevelPlan {
    uint32_t systems = 0u;                          // the count of systems the plan was built for
    uint32_t levels = 0u;                           // the count of levels
    ase::containers::Vector<uint32_t> level_of;     // per system: its level
    ase::containers::Vector<uint32_t> order;        // the systems by level, serial order inside a level
    ase::containers::Vector<uint32_t> level_first;  // per level: its first place in order; levels + 1 entries
    ase::containers::Vector<LevelPlanSets> sets;    // per system: its sets
};

/**
 * @brief Whether two systems conflict: they may not run side by side.
 * @param a The sets of the one.
 * @param b The sets of the other.
 * @return True when one must wait for the other.
 */
[[nodiscard]] bool level_conflict(const LevelPlanSets& a, const LevelPlanSets& b) noexcept;

/**
 * @brief Builds the levels of one schedule from its systems in serial order.
 * @param inputs The systems of the schedule, in serial order.
 * @param pool   The generated pool the rows point into.
 * @return The plan.
 */
[[nodiscard]] LevelPlan build_level_plan(const ase::containers::Vector<LevelPlanInput>& inputs,
                                         const uint32_t* pool);

}  // namespace ase::ecs::internal
