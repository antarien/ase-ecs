#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        slice_cursor.hpp
 * @design      DSGN_016
 * @brief       The slice of one call of a sliced system: which part of its set it works in this pass
 * @description PLAN_ASE_TICK T.7 point 2: every unit of the Cyclic tier splits its work into slices, keeps a cursor
 *              over its set, works one slice per pass and has worked the whole set once within its interval. A
 *              system of Dissemination declares itself sliced in its on_start (declare_sliced); App::run_schedule
 *              then calls it in every pass of the Dissemination round at its place in the schedule, with the
 *              SystemSliceCursor of that pass in the registry context, while every other system runs in the slice
 *              of its unit as before. An App that does not slice hands {0, 1}: the whole set in one call. A file
 *              of its own, so only the sliced systems and app.cpp include it (system.hpp is too wide to grow).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    ecs/module/build
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @created     2026-12-10
 * @modified    2026-12-10
 * @version     00.00.00.00000 [seed]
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

#include "entity.hpp"
#include <ase/containers/hash_map.hpp>
#include <entt/core/hashed_string.hpp>
#include <cstdint>

namespace ase::ecs {

/** The part of the set one call of a sliced system works: part "slice" of "slices", counted from 0. */
struct SystemSliceCursor {
    uint32_t slice = 0u;   // the part of this call
    uint32_t slices = 1u;  // the parts of one run
};

/** The systems that declared themselves sliced, by the hashed name, in the registry context. */
struct SlicedSystemSet {
    ase::containers::HashSet<uint32_t> names;
};

/** Declares the system named "name" sliced; called from its on_start. */
inline void declare_sliced(Registry& registry, const char* name) {
    auto* set = registry.ctx().find<SlicedSystemSet>();
    if (set == nullptr) {
        set = &registry.ctx().emplace<SlicedSystemSet>();
    }
    set->names.insert(entt::hashed_string::value(name));
}

/** Whether the system named "name" declared itself sliced. */
[[nodiscard]] inline bool is_sliced(const Registry& registry, const char* name) {
    const auto* set = registry.ctx().find<SlicedSystemSet>();
    return set != nullptr && set->names.find(entt::hashed_string::value(name)) != set->names.end();
}

/** The cursor of this call: {0, 1} outside a sliced round. */
[[nodiscard]] inline SystemSliceCursor slice_of(const Registry& registry) {
    const auto* cursor = registry.ctx().find<SystemSliceCursor>();
    if (cursor == nullptr || cursor->slices == 0u || cursor->slice >= cursor->slices) {
        return SystemSliceCursor{};
    }
    return *cursor;
}

}  // namespace ase::ecs
