#pragma once

/**
 * ASE ECS COMPONENT
 *
 * @file        ecs_app_sta_mod_ent_comp.hpp
 * @brief       Per-(module, schedule) entity count change row (Entity-per-Item)
 *              declared as running totals that only ever grow, so consumers
 *              difference them against their own cursors instead of resetting
 *              a shared value. It stands on the same row entity as the
 *              EcsAppStaModTimComponent of that (module, schedule) pair.
 * @description Carries how many live entities one module's systems left more,
 *              and how many fewer, than they found, summed over every tick of
 *              that module's systems in one schedule. App fills it in the same
 *              bracket around System::tick() that measures the wall time.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    property/quantitative/delta
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @parity      server_only
 * @created     2026-11-29
 * @modified    2026-11-29
 * @version     00.01.13.00063 [feat]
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
 * EcsAppStaModEntComponent - per-(module, schedule) entity count change row (Entity-per-Item)
 *
 * The registry aborts once its live entities reach the 20-bit entity space (EnTT
 * storage.hpp entity_at), and the abort names no unit. App reads the live count
 * of the registry - the entity storage's free_list(), never its size(), which is
 * the high-water mark of laid-out slots and never shrinks - right before and
 * right after every System::tick(). A rise adds to born, a fall to gone, rolled
 * up per source module beside the wall time (PLAN_ASE_VIVARIUM_PHASE_12_PERF, P1).
 *
 * ITS OWN COMPONENT ON THE TIME ROW'S ENTITY: the (module, schedule) key stands
 * once, in EcsAppStaModTimComponent of the same entity; a reader views both.
 * The two counts are a second data category (entity space, not wall time), so
 * they do not widen the time row.
 *
 * Counter discipline as for the time row: both are running totals the writer
 * only ever grows; consumers difference them against their own cursors.
 */
struct EcsAppStaModEntComponent {
    uint64_t born = 0;  // running total of live entities this module's systems left more than they found, per tick (grows only)
    uint64_t gone = 0;  // running total of live entities this module's systems left fewer than they found, per tick (grows only)
};

}  // namespace ase::ecs
