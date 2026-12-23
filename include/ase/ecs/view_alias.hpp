#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        view_alias.hpp
 * @brief       Storage and View1 to View4: the names ase-ecs gives EnTT's component storage and views
 * @description Fixed-arity aliases over entt::storage and entt::view, matching the World::view() ladder in world.hpp.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    structure/datatype
 * @usecase     usecase:101566 - defer entity destruction
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-18
 * @modified    2026-12-18
 * @version     00.00.00.00001 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY A FILE OF ITS OWN (header ratchet, WRFL_ASE_TIER_WIPE step 2): entity.hpp ends as the collector of its
 * purposes; the container aliases are a purpose of their own, beside the handle and the registry.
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

#include <entt/entt.hpp>

namespace ase::ecs {

/// Component storage traits
template<typename Component>
using Storage = entt::storage<Component>;

/** View Types (for querying entities) */

/// View with specific components (read/write)
/**
 * VIEW TYPE ALIASES — numbered, because an alias template cannot be overloaded.
 *
 * A function can carry the same name at several arities; `using` cannot. Fixed arities
 * therefore force distinct names here, and that is a consequence of the required form, not a
 * rename to dodge a rule: the old `View<A, B>` spelling has **zero** uses in the tree
 * (measured 2026-08-22 with comments and string literals masked, against a positive control
 * that finds 33419 `registry.view<>` calls). No call site changes.
 *
 * ARITY FOUR matches the World::view() ladder in world.hpp so the two do not diverge. Whoever
 * needs a fifth adds one line here and one overload there.
 */
template<typename C0>
using View1 = entt::view<entt::get_t<C0>>;

template<typename C0, typename C1>
using View2 = entt::view<entt::get_t<C0, C1>>;

template<typename C0, typename C1, typename C2>
using View3 = entt::view<entt::get_t<C0, C1, C2>>;

template<typename C0, typename C1, typename C2, typename C3>
using View4 = entt::view<entt::get_t<C0, C1, C2, C3>>;

}  // namespace ase::ecs
