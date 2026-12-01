#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        destroy.hpp
 * @brief       destroy_batch - destroys a range of entities and touches only the pools that can hold them
 * @description The range destroy of EnTT v3.13 (registry::destroy(first, last)) sorts the range to the
 *              front of the entity storage and then calls remove(from, to) on EVERY registered pool, so
 *              each destroyed entity costs one sparse lookup per pool, empty pools included. destroy_batch
 *              does the same sort and the same erase of the entity storage, but walks a pool smaller than
 *              the range by its own entries instead: a pool pays min(its size, the range) lookups.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    state/lifecycle
 * @usecase     usecase:100589 - retire terrain entities
 * @actor       Server Component Orchestrator (SERVCOMORC)
 * @created     2026-11-30
 * @modified    2026-11-30
 * @version     00.00.01.00001 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY IT EXISTS
 *
 * Measured 2026-11-30 with perf task-clock on the terrain long walk of build 1130u
 * (data/probes/runs/strm_long_walk_profile_1130u.txt): after the owner marks of the hub managers, 52 % of the
 * run sat in one loop of the test body, a membership test of every retired sample against every pool - the
 * inlined remove(from, to) of registry::destroy. TerrainDelClnSystem retires the chunks and their samples
 * of the running world through the same call, so every retired chunk paid it in the frame as well.
 *
 * WHY A FILE OF ITS OWN: entity.hpp, the vocabulary, is included by every unit of the tree, and a function
 * added there would recompile all of them. A caller of the batch destroy includes this file; nobody else
 * sees it.
 *
 * WHAT STAYS THE SAME AS registry::destroy
 *
 * - every entity of the range must be valid and stand in it once
 * - every component pool emits its destroy signal for each entity it held (remove goes through the mixin)
 * - the entity storage erases the range last, so on_destroy<Entity> listeners (the hub managers) run
 *   after every component is gone and the identifiers are released with a new version
 *
 * HOW A SMALL POOL FINDS THE RANGE
 *
 * sort_as puts the n entities of the range at the packed positions [head - n, head) of the entity storage,
 * head being the number of entities in use (begin(0) of the storage iterates down from head - 1). An entity
 * of a pool belongs to the range exactly when its index in the entity storage lies there. The pool is walked
 * from its last entry down: a remove moves the last entry into the freed slot, and that entry was already
 * looked at. A tombstone of an in-place pool is skipped, it names no entity.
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

#include <cstddef>
#include <iterator>

namespace ase::ecs {

/**
 * @brief Destroys every entity of [first, last) and releases its identifier, as registry::destroy does.
 * @param registry The registry that holds the entities.
 * @param first An iterator to the first entity of the range; the range may be a view of the registry.
 * @param last An iterator past the last entity of the range.
 */
template<typename It>
void destroy_batch(Registry& registry, It first, It last) {
    auto& entities = registry.storage<Entity>();
    const auto count = static_cast<std::size_t>(std::distance(first, last));
    if (count == 0u) {
        return;
    }
    entities.sort_as(first, last);

    const auto head = static_cast<std::size_t>(entities.free_list());
    const std::size_t low = head - count;
    const auto from = entities.cbegin(0);
    const auto to = from + static_cast<std::ptrdiff_t>(count);

    for (auto [id, pool] : registry.storage()) {
        (void)id;
        if (&pool == &entities || pool.empty()) {
            continue;
        }
        if (pool.size() >= count) {
            pool.remove(from, to);
            continue;
        }
        for (std::size_t slot = pool.size(); slot-- > 0u;) {
            const Entity held = pool.data()[slot];
            if (held == entt::tombstone || !entities.contains(held)) {
                continue;
            }
            const std::size_t at = entities.index(held);
            if (at >= low && at < head) {
                pool.remove(held);
            }
        }
    }

    entities.erase(from, to);
}

}  // namespace ase::ecs
