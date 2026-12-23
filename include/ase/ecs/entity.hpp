#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        entity.hpp
 * @brief       The ECS vocabulary - collector of the entity handle, registry alias, id helpers and view aliases
 * @description A pure collector (header ratchet, WRFL_ASE_TIER_WIPE step 2): it holds only the includes of the
 *              sub-headers that carry its purposes. The handle stands in entity_handle.hpp, the registry in
 *              registry.hpp, the id helpers in entity_id_util.hpp, the storage and view aliases in view_alias.hpp.
 *              A reader of one purpose includes its sub-header directly.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    structure/datatype
 * @usecase     usecase:101566 - defer entity destruction
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-08-30
 * @modified    2026-12-18
 * @version     00.01.14.00065 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY THIS FILE EXISTS (split from system.hpp, 2026-08-30)
 *
 * system.hpp carried 625 lines and three purposes: this vocabulary, the System base class, and
 * the World facade. The band rule names that a missing separation, and the seam here is not a
 * matter of taste - it is what makes the other two SEPARABLE AT ALL. World needs Entity and
 * Registry; System needs them too. Leaving them in either file would force the other to include
 * it, and a mutual include is not a seam, it is a knot.
 *
 * WHY IT IS NOT CALLED types.hpp, WHICH IS WHERE A READER WOULD LOOK FIRST
 *
 * It was, for about ten minutes. The validator types a file by its NAME, and `types\.hpp$` wins
 * over the core-header catch-all: a file called types.hpp is the module's SSOT for CONSTANTS, and
 * its required header block says so ("All constants defined (no magic numbers in code)"). This
 * file defines no constant at all - it defines aliases. Filling that template in would have made
 * the gate green by writing a promise the file does not keep, and the next reader would look here
 * for values that live in schedule.hpp and app.hpp. The name follows the content instead.
 *
 * WHY IT IS A COLLECTOR (2026-12-18)
 *
 * More than 4000 own units of one build include this file, so no line of its own may change: every
 * changed line compiles all of them again. Each purpose went into a sub-header of its own, character
 * for character, and a change to one compiles only the units that read it.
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
#include <ase/ecs/entity_id_util.hpp>
#include <ase/ecs/registry.hpp>
#include <ase/ecs/view_alias.hpp>
