#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        run_shuffle.hpp
 * @design      DSGN_016
 * @brief       Run shuffle: one seeded permutation of the systems of every level of a schedule
 * @description ARCH_ASE_SCHEDULE 6.1a migration 3 (P1105 B3, register F2122): the systems of one level of a schedule
 *              share no write (internal/level_plan.hpp), so any order among them computes the serial result. A system
 *              that still depends on the order of two such systems hides a dependency the plan does not see, and a
 *              run in another order shows it. With a RunShuffleSeed in the registry context, App::run_schedule
 *              (tick_runs in app.cpp) orders the runs inside every level by mix(seed ^ name hash) and keeps the
 *              order of the levels; with one lane it walks the same levels serially, so one lane and every lane tick
 *              one permutation for one seed. Without the entry nothing changes: one lane ticks in serial order.
 *
 *              The seed lives in the registry context like RunConditionTable (run_condition.hpp), so neither App nor
 *              SystemBuilder changes shape and no unit outside app.cpp and its setters compiles again for it
 *              (CLAUDE.md R009: no tier wipe). The embedded host sets it before start() (kernel_host_shuffle.hpp).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    ecs/module/build
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-18
 * @modified    2026-12-18
 * @version     00.00.00.00000 [seed]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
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

#include <cstdint>

namespace ase::ecs {

/** The seed of the run shuffle, in the registry context; its presence switches the shuffle on. */
struct RunShuffleSeed {
    uint64_t seed = 0u;
};

// splitmix64 (Steele, Lea, Flood 2014): the place of a run inside its level
inline constexpr uint64_t RUN_SHUFFLE_MIX_ADD = 0x9e3779b97f4a7c15ull;
inline constexpr uint64_t RUN_SHUFFLE_MIX_MUL_A = 0xbf58476d1ce4e5b9ull;
inline constexpr uint64_t RUN_SHUFFLE_MIX_MUL_B = 0x94d049bb133111ebull;
inline constexpr uint32_t RUN_SHUFFLE_MIX_SHIFT_A = 30u;
inline constexpr uint32_t RUN_SHUFFLE_MIX_SHIFT_B = 27u;
inline constexpr uint32_t RUN_SHUFFLE_MIX_SHIFT_C = 31u;

/**
 * @brief The key a run sorts by inside its level.
 * @param seed      The seed of the shuffle.
 * @param name_hash entt::hashed_string of the system's name().
 * @return The same key for the same seed and name on every lane count.
 */
[[nodiscard]] constexpr uint64_t run_shuffle_key(uint64_t seed, uint32_t name_hash) noexcept {
    uint64_t z = (seed ^ static_cast<uint64_t>(name_hash)) + RUN_SHUFFLE_MIX_ADD;
    z = (z ^ (z >> RUN_SHUFFLE_MIX_SHIFT_A)) * RUN_SHUFFLE_MIX_MUL_A;
    z = (z ^ (z >> RUN_SHUFFLE_MIX_SHIFT_B)) * RUN_SHUFFLE_MIX_MUL_B;
    return z ^ (z >> RUN_SHUFFLE_MIX_SHIFT_C);
}

}  // namespace ase::ecs
