#pragma once

/**
 * ASE ECS COMPONENT
 *
 * @file        ecs_app_sta_mod_peak_comp.hpp
 * @brief       Per-(module, schedule) longest single system run, beside the time row
 * @description Carries the longest wall time one system of a module took in one run of one schedule so far. It
 *              stands on the row entity of EcsAppStaModTimComponent; App raises it while bracketing System::tick()
 *              and names the system in a log line each time it rises, so a budget run that names only
 *              unit@schedule (AC-AVT-ECS-0007, register B2579) learns which system inside it costs the time.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    property/temporal/duration
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @parity      server_only
 * @created     2026-12-07
 * @modified    2026-12-07
 * @version     00.00.00.00001 [seed]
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
 * EcsAppStaModPeakComponent - the longest single system run of one (module, schedule) row
 *
 * Grows only, as the totals of the time row do: a new longest run raises it and writes one line that names the
 * system, so a steady tick adds no line and the first passes name every system that sets a new longest run.
 */
struct EcsAppStaModPeakComponent {
    uint64_t top_peak_us = 0;  // the longest single system run of this module in this schedule so far, microseconds
};

}  // namespace ase::ecs
