#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        entity_id_util.hpp
 * @brief       entity_id and entity_version: the integral id and the version part of an entity handle
 * @description Two pure readers of a handle, for the few units that print or key an entity by its number.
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
 * purposes; these helpers have a reader circle of three files (measured 2026-12-18), the handle one of thousands.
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

#include <ase/ecs/entity_handle.hpp>

#include <cstdint>

namespace ase::ecs {

/**
 * @brief Get numeric ID from entity
 * @param entity The entity handle to read
 * @return The entity's integral id, index and version packed as EnTT stores them
 */
[[nodiscard]] inline uint32_t entity_id(Entity entity) {
    return static_cast<uint32_t>(entt::to_integral(entity));
}

/**
 * @brief Get entity version
 * @param entity The entity handle to read
 * @return The version part of the handle, which distinguishes a reused index
 */
[[nodiscard]] inline uint32_t entity_version(Entity entity) {
    return entt::to_version(entity);
}

}  // namespace ase::ecs
