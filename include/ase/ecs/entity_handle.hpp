#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        entity_handle.hpp
 * @brief       The entity handle: the Entity alias, its frozen id width and the null entity
 * @description Entity is EnTT's handle, a 32-bit id of 20-bit index and 12-bit version. The assertion freezes that
 *              width as a wire contract, and NullEntity names the handle no entity carries. Every system and every
 *              component that holds a reference reads these names.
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
 * WHY A FILE OF ITS OWN (header ratchet, WRFL_ASE_TIER_WIPE step 2): entity.hpp is read by more than 4000 units of a
 * build and ends as the collector of its purposes. The handle is the purpose nearly every unit reads; the id helpers
 * (entity_id_util.hpp), the registry (registry.hpp) and the storage and view aliases (view_alias.hpp) each stand in
 * a header of their own, so a change to one of them compiles only its readers again.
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

#include <entt/entity/entity.hpp>

#include <cstdint>

namespace ase::ecs {

/// Entity handle
using Entity = entt::entity;

// WIRE CONTRACT A6 (PLAN_ASE_COMPUTE_MOD_AXIS.md T1): the entity id width is FROZEN
// as a wire contract - u32 (20-bit index, 12-bit version). An ENTT_ID_TYPE override
// is forbidden: the only mismatch guard EnTT ships is MSVC-only (config.h detect_
// mismatch), so under Linux NOTHING else stops two binaries of different id width
// from being mixed on one wire. This assert makes the freeze a build error instead.
static_assert(sizeof(entt::entity) == sizeof(uint32_t),
              "ENTT_ID_TYPE must stay the uint32 default - the entity id width is a "
              "frozen wire contract (region_wire.hpp EntitySnap, mod-axis condition A6)");

/// Null entity constant
inline constexpr Entity NullEntity = entt::null;

}  // namespace ase::ecs
