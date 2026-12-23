#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        dependency_sorter.hpp
 * @brief       Topological sort for system dependencies
 * @description Sorts systems within each schedule based on run_after dependencies
 *              using Kahn's algorithm. Returns error on cycle detection. Runs once
 *              after the modules registered their systems and before the first tick.
 *              Dissemination runs in slices of whole chains, so its chains are laid
 *              one behind the other (register B4402).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation/algorithm
 * @usecase     usecase:101524 - register the module systems
 * @actor       Unit Lifecycle Conductor (UNITLIFCON)
 * @created     2026-02-01
 * @modified    2026-12-21
 * @version     00.01.13.00064 [feat]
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

#include <ase/ecs/internal/system_registry.hpp>

#include <cstdint>
#include <string>
#include <ase/containers/vector.hpp>

namespace ase::ecs::internal {

// The passes one run of Dissemination is laid over (app.cpp, the comment above DissSliceRound). The slice plan and
// the chain rule of the sorter read this one number: a provider of more systems than there are slices joins no chain.
constexpr uint32_t DISSEMINATION_SLICES = 8u;

// Cycle detection result

struct CycleError {
    Schedule schedule;
    ase::containers::Vector<std::string> cycle_participants;  // Systems involved in cycle
};

// Dependency sorter

/**
 * @brief The chain of every system: the systems of one unit that reach each other over run_after.
 *
 * A calculation and the publish that reads it have to run in one pass, so a chain moves whole (register B3589). A
 * provider of more systems of its unit than DISSEMINATION_SLICES joins none of them (register P1186).
 *
 * @param deps For every place the places it runs after.
 * @param units For every place the unit (module) of its system.
 * @return For every place the lowest place of its chain.
 */
[[nodiscard]] ase::containers::Vector<uint32_t> run_after_chains(
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& deps,
    const ase::containers::Vector<uint32_t>& units);

/**
 * @brief Lays the systems of a schedule chain behind chain.
 *
 * Every entry of deps holds. Two writers of one key keep the order they have in `order`: the lane journal lands
 * their writes by it (ARCH_ASE_SCHEDULE 6.1a rule 4). A reader of a key keeps its place behind the writer before it and
 * before the writer after it: the level plan reads which of two meeting systems comes first from this order, and a
 * reader moved ahead of its writer would read the pass before (register B4402). A chain begins once nothing outside it
 * is left to wait for; where no such chain is ready, the first ready system of `order` runs next.
 *
 * @param order The places in an order that holds every entry of deps.
 * @param deps For every place the places it runs after.
 * @param units For every place the unit (module) of its system.
 * @param keys For every place the hashes of the keys its system writes: storages, context entries and hub keys.
 * @param reads For every place the hashes of the keys its system reads; empty where no place reads a key.
 * @return The places, chain behind chain.
 */
[[nodiscard]] ase::containers::Vector<uint32_t> lay_chains(
    const ase::containers::Vector<uint32_t>& order,
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& deps,
    const ase::containers::Vector<uint32_t>& units,
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& keys,
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& reads = {});

/**
 * Sort systems within each schedule by their dependencies.
 *
 * Uses Kahn's algorithm for topological sort. The systems of Dissemination are laid by lay_chains after it.
 *
 * IMPORTANT: This function stores INDICES during sorting, and only
 * reorders the actual pointers AFTER confirming no cycle exists.
 * This prevents the null pointer bug where moving during iteration
 * would corrupt the vector on cycle detection.
 *
 * @param registry System registry to sort (modified in-place)
 * @return Empty vector on success, list of CycleErrors on failure
 */
ase::containers::Vector<CycleError> sort_systems_by_dependencies(SystemRegistry& registry);

}  // namespace ase::ecs::internal
