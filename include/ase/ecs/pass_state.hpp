#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        pass_state.hpp
 * @brief       The pass state of ase-ecs: a component type its owner computes while other systems read it
 * @description The one system that owns T writes the new state of T through ecs::next<T>(registry, e) and reads T as
 *              it stands; nothing else asks for it. Each type next<T> is written for announces itself once when its
 *              library loads, and the App lays the second storage of every announced type before the next run of a
 *              schedule (app.cpp lay_announced_pass_states, P1105 B1), so no system keeps its type by hand
 *              (keep_new_state stays the step the App runs per type). Every other system reads T through its plain views
 *              and so reads the state the pass began with. After every run of a schedule App::run_schedule lays the new
 *              state into T, storage by storage on the lanes (app.cpp settle_pass_states), so the next run reads what
 *              this one computed. The same start state gives the same new state on one lane, on every lane and in any
 *              order of the systems (ARCH_ASE_SCHEDULE section 6.1a rules 0, 1, 2, 6).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-18
 * @modified    2026-12-18
 * @version     00.00.00.00002 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY THE OWNER NAMES THE NEW STATE (F2079 6d, rule 2 beside rule 3): the Registry stays the plain EnTT registry and
 * nothing intercepts its methods (journal.hpp), so a view of T names one storage for every system. Only the owner can
 * therefore name a second one; its readers keep their code unchanged and read T, whose home stays the storage of T.
 * The generated access table counts a write through next<T> as a write of the new state, never of T
 * (gen_system_access.py), so the owner and every reader of T stand in one level.
 *
 * WHAT SETTLING DOES: an entity T no longer holds leaves the new state; an entity the new state holds lays its new
 * value into T; an entity laid in T during the run (journal.emplace) enters the new state with the value it was laid
 * with. Both storages are laid before a run and never in a pass (rule 8); next<T> lays the new value of an entity the
 * run laid, from its start value, inside the storage the owner alone writes.
 *
 * WHY THE TYPE ANNOUNCES ITSELF (P1105 B1, ARCH_ASE_SCHEDULE 6.1a rule 1): the generated access table names the types
 * written to their new state only as hashes, and a storage of T is laid only where T is known. The one place that
 * knows T without any system doing more is the instantiation of next<T>: it announces keep_new_state<T> once per
 * process, at the load of the library that writes it, into the list announce_pass_state keeps. The list holds code,
 * never state of the world, and is read by the App between runs, never by a lane.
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
#include <ase/ecs/registry.hpp>

#include <entt/core/hashed_string.hpp>
#include <entt/core/type_info.hpp>

#include <cstdint>
#include <type_traits>

namespace ase::ecs {

/** Lays the new state of one kept type into the type; run by the App after every run of a schedule. */
using PassStateSettle = void (*)(Registry& registry);

/**
 * @brief Registers the settling of one kept type with the App of this registry, once per storage.
 * @param registry The registry whose schedules run.
 * @param storage The id of the storage of the new state (new_state_id).
 * @param settle The settling of its type.
 */
void keep_pass_state(Registry& registry, uint32_t storage, PassStateSettle settle);

/** Lays both storages of one type written to its new state and registers its settling (keep_new_state<T>). */
using PassStateLay = void (*)(Registry& registry);

/**
 * @brief Announces one type written to its new state; run once per type and library at its load (next<T>).
 * @param lay The laying of its storages.
 * @return Always true, so the announcement initialises a constant.
 */
bool announce_pass_state(PassStateLay lay);

/**
 * @brief The id of the storage that holds the new state of T: the hash of the type, set apart by the hash of
 *        "ase.next".
 * @return The id registry.storage<T>(id) lays and finds the new state under.
 */
template <typename T>
[[nodiscard]] constexpr uint32_t new_state_id() noexcept {
    return static_cast<uint32_t>(entt::type_hash<T>::value()) ^
           static_cast<uint32_t>(entt::hashed_string::value("ase.next"));
}

/**
 * @brief Lays the new state of T into T (the description of this file, WHAT SETTLING DOES).
 * @param registry The registry that holds both storages.
 */
template <typename T>
void settle_pass_state(Registry& registry) {
    auto& start = registry.storage<T>();
    auto& fresh = registry.storage<T>(new_state_id<T>());
    for (size_t place = fresh.size(); place > 0u; --place) {
        const Entity entity = fresh.data()[place - 1u];
        if (!start.contains(entity)) {
            fresh.erase(entity);
        }
    }
    for (size_t place = 0u; place < start.size(); ++place) {
        const Entity entity = start.data()[place];
        if (fresh.contains(entity)) {
            start.get(entity) = fresh.get(entity);
        } else {
            fresh.emplace(entity, start.get(entity));
        }
    }
}

/**
 * @brief Keeps the new state of T apart from T: lays both storages and registers the settling of T. Run by the App
 *        for every announced type before the next run of a schedule (app.cpp lay_announced_pass_states).
 * @param registry The registry whose schedules run.
 */
template <typename T>
void keep_new_state(Registry& registry) {
    static_assert(!std::is_empty_v<T>, "a tag holds no value: it changes through the journal, never as a new state");
    (void)registry.storage<T>();
    (void)registry.storage<T>(new_state_id<T>());
    keep_pass_state(registry, new_state_id<T>(), &settle_pass_state<T>);
    settle_pass_state<T>(registry);
}

/** The announcement of T: initialised once per library that instantiates next<T>, before its first pass. */
template <typename T>
inline const bool new_state_announced = announce_pass_state(&keep_new_state<T>);

/**
 * @brief The new state of the T of one entity, the value its owner computes in this run. An entity the run laid gets
 *        its new value from its start value first, in the storage the owner alone writes.
 * @param registry The registry that holds both storages (the App laid them from the announcement of T).
 * @param entity An entity that holds T.
 * @return The new value, written by the owner; readers read it after the run of the schedule.
 */
template <typename T>
[[nodiscard]] T& next(Registry& registry, Entity entity) {
    (void)new_state_announced<T>;
    auto& fresh = registry.storage<T>(new_state_id<T>());
    if (!fresh.contains(entity)) {
        return fresh.emplace(entity, registry.storage<T>().get(entity));
    }
    return fresh.get(entity);
}

}  // namespace ase::ecs
