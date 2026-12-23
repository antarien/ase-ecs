#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        system.hpp
 * @brief       Collector of the System base class every ECS system derives from
 * @description A pure collector (header ratchet, WRFL_ASE_TIER_WIPE step 2): it holds only the include of the
 *              sub-header that carries its purpose. The System base class stands in system_base.hpp, written in
 *              the entity handle and the Registry alone. A reader that names the base class may include either.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    structure/datatype
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-01-15
 * @modified    2026-12-20
 * @version     00.01.13.00064 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY IT IS A COLLECTOR (2026-12-20)
 *
 * 4542 own units of the app build include this file, so no line of its own may change: every changed line compiles
 * all of them again. Until today it included the collector entity.hpp, and through it entity_id_util.hpp and
 * view_alias.hpp reached 4659 of 5248 units of the app while no system named them (validate_used_type_includes). The
 * base class went character for character into system_base.hpp, which includes entity_handle.hpp and registry.hpp
 * alone. Whoever names entity_id or entity_version includes ase/ecs/entity_id_util.hpp, whoever names Storage or
 * View1..View4 includes ase/ecs/view_alias.hpp.
 *
 * The World facade lives in ase/ecs/world.hpp and the containers in ase/containers/. The common component tags
 * (EcsDstrTag, EcsDtyTag, EcsCrtdTag, EcsPendSyncTag) stand one per header under ase/ecs/components/tag/. Build
 * order between systems is stated where they are registered, with SystemBuilder::run_after in app.hpp, never inside
 * the system.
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

#include <ase/ecs/system_base.hpp>
