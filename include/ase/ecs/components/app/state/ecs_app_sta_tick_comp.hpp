#pragma once

/**
 * ASE ECS COMPONENT
 *
 * @file        ecs_app_sta_tick_comp.hpp
 * @brief       Clock of the Kinetic tier after the last tick (singleton)
 * @description Carries what the tick scheduler knows about the clock of the Kinetic tier after each tick: the
 *              simulated time of its last fixed step, the time left on its account, the fixed steps of the last tick
 *              and the number of ticks. Written by App at the end of every tick, read by the embedding host for the
 *              handover to the drawing and for its measurement (PLAN_ASE_TICK T.4 points 3 and 4).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    property/temporal/schedule/timing
 * @parity      server_only
 * @design      DSGN_016
 * @usecase     usecase:100357 - run the tick loop
 * @created     2026-12-06
 * @modified    2026-12-06
 * @version     00.01.13.00065 [feat]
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
 * EcsAppStaTickComponent - Clock of the Kinetic tier after the last tick (Singleton)
 *
 * The tick scheduler is private to App; App writes its readings into this singleton once per tick, the same seam
 * as EcsAppStaTimComponent, running upward only. No Hub values: ase-ecs is L1 and ase-hub is an L3 module, so the
 * readers hold this component directly. The net of the account stands in EcsAppStaNetComponent.
 *
 * kinetic_time_s is the number of fixed steps since the App was built times 1/30 s; two runs are compared at the
 * same value (PLAN_ASE_TICK T.6), and the handover stamps each finished state with it (T.4 point 3).
 */
struct EcsAppStaTickComponent {
    double kinetic_time_s = 0.0;      // simulated time after the last fixed step of the Kinetic tier (s)
    double kinetic_account_s = 0.0;   // time left on the Kinetic account after the tick (s)
    uint64_t ticks = 0;               // ticks since the App was built (sample cursor for readers)
    uint32_t kinetic_last_steps = 0;  // fixed steps the Kinetic tier ran in the last tick
};

}  // namespace ase::ecs
