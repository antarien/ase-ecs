#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        level_lane.hpp
 * @brief       level_lane, level_place, level_lanes and on_level_end - what a library learns of a handed level
 * @description App::run_schedule hands a level of systems without a conflict to the lanes of its pool (F2079). A
 *              library a system calls (ase-hub) asks here whether the calling thread ticks a member of such a level,
 *              on which lane and at which serial place, and registers a function the scheduler runs on its own
 *              thread after every handed level, before the next level starts. The library keeps the changes a
 *              member cannot make beside the other lanes (a storage that grows, an entity created) per lane while
 *              the level runs, and applies them in that function in serial order, so the pass ends with the state
 *              the serial run leaves. The scheduler owns the lanes: no system starts a thread or takes a lock.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-17
 * @modified    2026-12-18
 * @version     00.00.00.00003 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY IT EXISTS (F2079 point 4)
 *
 * Every hub writer belonged to one conflict class, because hub::set lays the value entity of a new key and marks
 * the one of a changed key in storages every hub writer shares (modules/ase-hub/src/hub/api.cpp set: create,
 * HubValDtyTag, HubValSndTag, HubValRmtTag). One class capped the gain at 2.15-fold in the kernel run and 2.24-fold
 * in the Godot run on four cores. With these functions the hub keeps those changes per lane and applies them after
 * the level, so two hub writers wait for each other only where they name the same key.
 *
 * WHY A FILE OF ITS OWN, AND NOT app.hpp OR destroy_defer.hpp: app.cpp defines the functions and the hub includes
 * the header; no other unit sees it, and a change here compiles those two again, never every system. It defines no
 * constant, so it is no types.hpp (entity.hpp records why that name would make it the SSOT of constants), and it
 * exports no symbol and defines no macro, so neither rule conflict plugin_interface.hpp carries on purpose stands
 * here. It is no part of the World facade either (world.hpp runs nothing): the lanes are run by App. The lane of a
 * thread is state of the scheduler that runs the lanes: app.cpp holds it, this header none.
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

#include <ase/ecs/entity.hpp>
#include <ase/ecs/journal.hpp>

#include <cstdint>

namespace ase::ecs {

/** A function the scheduler runs after every handed level, with the context it was registered with. */
using LevelEnd = void (*)(Registry& registry, void* context);

/**
 * @brief The lane the calling thread ticks a member of a handed level on.
 * @param registry The registry whose schedule runs.
 * @return 1 for the first lane up to level_lanes(); 0 when the thread ticks no handed level (the serial loop, a
 *         system that ticks alone, every phase outside a schedule).
 */
[[nodiscard]] uint32_t level_lane(Registry& registry) noexcept;

/**
 * @brief Whether other lanes may tick beside the calling thread: it ticks a member of a level the scheduler handed
 *        to its pool. A level kept on the scheduler's thread (one member, or the first tick of a creator) runs its
 *        members one after the other with no lane beside them, so a storage laid there changes no map another lane
 *        reads, while its structural changes still wait for the level end (B3998).
 * @param registry The registry whose schedule runs.
 * @return true on a lane of a handed level; false off a lane and on a level kept on the scheduler's thread.
 */
[[nodiscard]] bool level_shared(Registry& registry) noexcept;

/**
 * @brief The serial place of the system the calling thread ticks in its handed level.
 * @param registry The registry whose schedule runs.
 * @return Its index in the schedule, the order the serial loop would tick it in; 0 when level_lane() is 0.
 */
[[nodiscard]] uint32_t level_place(Registry& registry) noexcept;

/**
 * @brief The count of lanes a handed level runs on: the cores the operating system allows the process, read once
 *        when the scheduler lays its pool (laid here when it stands not yet). A library sizes its per-lane stores
 *        with it before the first pass.
 * @param registry The registry whose schedules run.
 * @return At least 1.
 */
[[nodiscard]] uint32_t level_lanes(Registry& registry);

/**
 * @brief Registers fn to run on the scheduler's thread after every handed level of every schedule of this registry,
 *        before the next level starts, in the order of registration. Called once, before the first pass (on_start).
 * @param registry The registry whose levels end.
 * @param fn The function.
 * @param context Handed to fn unchanged; it outlives the registry's passes.
 */
void on_level_end(Registry& registry, LevelEnd fn, void* context);

}  // namespace ase::ecs
