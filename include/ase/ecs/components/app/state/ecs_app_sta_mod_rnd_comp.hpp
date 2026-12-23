#pragma once

/**
 * ASE ECS COMPONENT
 *
 * @file        ecs_app_sta_mod_rnd_comp.hpp
 * @brief       Per-(module, schedule) round count row (Entity-per-Item), a running total that only ever grows. It
 *              stands on the same row entity as the EcsAppStaModTimComponent of that (module, schedule) pair.
 * @description Carries in how many rounds of a schedule the systems of one module ran. Dissemination runs in slices:
 *              one round of the interval is laid over several passes, and a module with sliced systems runs in every
 *              pass of a round. The slice plan weighs every chain with the time of its module per round, the summed
 *              time of the time row divided by these rounds; outside the sliced Dissemination a round is a pass.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    property/quantitative/delta
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @parity      server_only
 * @register    B3973
 * @created     2026-12-18
 * @modified    2026-12-18
 * @version     00.00.00.00000 [seed]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * ECS COMPONENT COMPLIANCE
 *
 * [ ] DATA fields ONLY - No methods
 * [ ] NO .cpp file - Header-only
 * [ ] ONLY zero-initialization (= 0, = 0.0f, = false, = {})
 * [ ] No magic numbers in defaults (use types.hpp constants)
 * [ ] Entity references initialized to = 0 (systems set values)
 * [ ] Single responsibility (one data category)
 * [ ] No God-Component (unrelated fields)
 * [ ] Large data in registry.ctx()? (component has only lookup ID!)
 * [ ] Tag structs end with Tag suffix - N/A (not a tag)
 * [ ] Filename: prefix/suffix NOT abbreviated, words between = 3-4 chars
 * [ ] Struct name derived from filename (snake_case to PascalCase)
 * [ ] 1 File = 1 Component
 * [ ] File in correct category subfolder
 * [ ] SHARED components listed in codegen.json components.shared
 * [ ] Pointer components in codegen.json components.server_only
 * [ ] Strings < 64 bytes use char[N] fixed arrays
 * [ ] Strings 64-256 bytes use appropriately sized char[N]
 * [ ] Strings > 256 bytes use registry.ctx() with lookup ID?
 * [ ] NO Entity-per-Character (strings are single attributes, not N-Items!)
 * [ ] Lookup-only strings use uint32_t hash (entt::hashed_string)
 * [ ] NO std::shared_ptr in components (use Flyweight Pattern via ctx!)
 * [ ] NO void* in components (use Flyweight Pattern via ctx!)
 * [ ] NO uint64_t as pointer concept (use uint32_t ID + ResourceManager via ctx!)
 * [ ] External library objects (shared_ptr, handles) in ResourceManager via ctx()
 * [ ] Component stores ONLY primitive ID (uint32_t) referencing external resource
 */

#include <cstdint>

namespace ase::ecs {

/**
 * EcsAppStaModRndComponent - per-(module, schedule) round count row (Entity-per-Item)
 *
 * THE PLAN WEIGHS A ROUND, NOT A PASS (register B3973, AC-AVT-ADP-GODOT-0004): the time row counts every pass a
 * system of the module ran in, so for ase-gis, whose sliced systems run in all slices of a Dissemination round, the
 * time per run gave its one heavy pass about 1/8 of its weight, and the plan laid every chain of it into one slice.
 * Measured by the session loader in the adapter run 1797567454: ase-gis@Dissemination 24441 us in one pass.
 *
 * ITS OWN COMPONENT ON THE TIME ROW'S ENTITY: the (module, schedule) key stands once, in EcsAppStaModTimComponent of
 * the same entity; a reader views both. rounds is a running total the writer only ever grows; round_mark is the
 * serial of the round counted last, so a module counts once per round however many slices it ran in.
 */
struct EcsAppStaModRndComponent {
    uint64_t rounds = 0;      // running count of the rounds (Dissemination) or passes (every other schedule) it ran in
    uint64_t round_mark = 0;  // the serial of the round counted last (DissSliceRound::serial, or the pass outside it)
};

}  // namespace ase::ecs
