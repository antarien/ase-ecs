#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        registry.hpp
 * @brief       The Registry alias: the plain EnTT registry, the world every system ticks
 * @description Registry is entt::registry and nothing else: nothing wraps or intercepts its methods (ARCH_ASE_SCHEDULE
 *              section 6.1a rule 3). A structural change a system wants deferred to the end of the pass goes through
 *              the explicit journal interface of ase-ecs (journal.hpp), never through this type. The header
 *              brings all of EnTT, as entity.hpp did, so every reader keeps the views, signals and storages it used.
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
 * purposes; the registry is the purpose every system reads, beside the handle (entity_handle.hpp).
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

/// Entity registry (the "world")
using Registry = entt::registry;

}  // namespace ase::ecs
