#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        destroy_defer.hpp
 * @brief       destroy_defer and destroy_deferred - every cleanup system of Conclusion marks, one batch destroys
 * @description A cleanup system of Conclusion hands its marked entities to destroy_defer instead of destroying them;
 *              App::run_schedule calls destroy_deferred once after the last system of Conclusion, and one
 *              destroy_batch takes every entity handed over in the pass. The storages of the registry are walked
 *              once per pass instead of once per cleanup system.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    state/lifecycle
 * @usecase     usecase:101566 - defer entity destruction
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-09
 * @modified    2026-12-18
 * @version     00.00.00.00002 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY IT EXISTS (P0805, AC-AVT-ECS-0007)
 *
 * Every batch destroy walks every storage of the registry, empty ones passed, and the first walk of a pass meets a
 * cold cache. The cleanup systems of Conclusion each walked them in turn: KormusDelSystem 1042 us, PhytomerDelSystem
 * 409 us, PlantDelSystem 317 us and RadixDelSystem 313 us, each its slowest run in the 30 passes of the budget run of
 * 2026-12-09 07:49 (build/unit-acceptance/runs/output/ase-kernel-acceptance-test-1796813339.log; the
 * first of them pays the cold walk, probe data/probes/runs/b0805_cold_single_0730.txt). Handed over here, the
 * entities of every system go in one walk.
 *
 * WHY A FILE OF ITS OWN, AND NOT destroy.hpp: destroy.hpp is included by every cleanup system that destroys by
 * itself, and a change there compiles all of them again; a cleanup system that hands over includes this file, and
 * app.cpp does. Nobody else sees it. The name says what it holds: two functions, no constant, so it is no types.hpp
 * (entity.hpp records why that name would make it the SSOT of constants). It exports no symbol and defines no macro,
 * so neither rule conflict plugin_interface.hpp carries on purpose stands here. It is no part of the World facade
 * either (world.hpp runs nothing): the batch is driven by App, which runs the schedules.
 *
 * WHAT STAYS THE SAME
 *
 * - the entities go in Conclusion of the pass that marked them, after every system of Conclusion read them
 * - every component storage emits its destroy signal, the entity storage erases them last (destroy_batch)
 * - a test that drives a cleanup system by hand calls destroy_deferred where the App would
 *
 * THE HANDOVER is a storage of the registry under its own id: an entity handed over twice in one pass stands in it
 * once, and the storage empties with the batch, its own entities being destroyed with every other storage. The state
 * lives in the registry the caller passes, so the header holds none of its own.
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

#include <ase/ecs/destroy.hpp>
#include <ase/ecs/entity.hpp>

#include <entt/core/hashed_string.hpp>

#include <cstddef>

namespace ase::ecs {

/**
 * @brief The id of the storage that holds the entities handed over for the batch of this pass.
 * @return The hashed id of the handover storage.
 */
[[nodiscard]] constexpr entt::id_type destroy_defer_id() noexcept {
    return entt::hashed_string::value("ase.ecs.destroy.defer");
}

/**
 * @brief Hands every entity of [first, last) over to the batch destroy at the end of Conclusion.
 * @param registry The registry that holds the entities.
 * @param first An iterator to the first entity of the range; the range may be a view of the registry.
 * @param last An iterator past the last entity of the range.
 */
template<typename It>
void destroy_defer(Registry& registry, It first, It last) {
    auto& handed = registry.storage<void>(destroy_defer_id());
    for (; first != last; ++first) {
        if (!handed.contains(*first)) {
            handed.emplace(*first);
        }
    }
}

/**
 * @brief Destroys every entity handed over in this pass in one batch; App::run_schedule calls it after Conclusion.
 * @param registry The registry that holds the entities.
 * @return The number of entities destroyed.
 */
inline std::size_t destroy_deferred(Registry& registry) {
    auto* handed = registry.storage(destroy_defer_id());
    if (handed == nullptr || handed->empty()) {
        return 0u;
    }
    const std::size_t count = handed->size();
    destroy_batch(registry, handed->begin(), handed->end());
    return count;
}

}  // namespace ase::ecs
