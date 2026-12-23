#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        run_condition.hpp
 * @design      DSGN_016
 * @brief       Run conditions: whether a registered system ticks in a run of its schedule, and the dt it is handed
 * @description The run conditions of ARCH_ASE_SCHEDULE, section 4 "Run Conditions": always, never, resource_exists,
 *              resource_equals, any_with_component, none_with_component, every_n_ticks, run_once, on_change,
 *              on_enter, on_exit and the combinators all_of, any_of and not_condition. A module binds a condition to
 *              one of its systems by the system's name in its build(), run_if(app, "SystemName", condition); the App
 *              asks the table before every tick of a system (admit_run, called from App::run_schedule) and skips the
 *              tick when the condition says no. PLAN_ASE_TICK T.7 point 7 (operator 2026-12-06) orders this file;
 *              the Bevy-style file of the same name went with the old scheduler in 00a58a5 (2025-12-21).
 *
 *              A SKIPPED RUN IS NEVER LOST TIME: the dt of every run of the schedule a system did not tick in is
 *              owed to it, and the next run it ticks in hands it the sum, so a system on every_n_ticks(5) in Cyclic
 *              computes five seconds in each of its runs, the time since its last run, as
 *              modules/ase-bdi/src/lod/bdi_lod_sys.cpp:tick_rate_to_divisor counts its divisor against the dt of its
 *              tier. A condition decides how often a system computes, never what it computes.
 *
 *              A condition is a tree of plain nodes (RunConditionNode), each asked through a function pointer with
 *              its own counter and memory; a combinator names the range of its children. The table lives in the
 *              registry context (RunConditionTable), so neither SystemBuilder nor App changes shape and no unit
 *              outside the modules that bind a condition compiles again for it (CLAUDE.md R009: no tier wipe).
 *              Every child of a combinator is asked in every run, never cut short, so a counter inside it
 *              (every_n_ticks, run_once) counts every run of the schedule. The value a condition compares
 *              (resource_equals, on_change, on_enter, on_exit) is an integral or enumeration resource, the state of
 *              a state machine, held as 64 bits.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    ecs/module/build
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Component System (ECS)
 * @created     2026-12-06
 * @modified    2026-12-06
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

#include "app_unit.hpp"
#include "entity.hpp"
#include "system.hpp"

#include <ase/containers/hash_map.hpp>
#include <ase/containers/vector.hpp>
#include <entt/core/hashed_string.hpp>

#include <cstdint>

namespace ase::ecs {

struct RunConditionNode;

/** How a node is asked: the registry, the node with its counter and memory, the whole node list for its children. */
using RunConditionAsk = bool (*)(Registry& registry, RunConditionNode& node,
                                 ase::containers::Vector<RunConditionNode>& nodes);

/** One node of a condition tree: its question, its counter and memory, and the range of its children. */
struct RunConditionNode {
    RunConditionAsk ask = nullptr;  // the question of the node
    uint64_t counter = 0u;          // runs asked so far (every_n_ticks, run_once)
    uint64_t every = 0u;            // every_n_ticks: runs of the schedule per tick of the system
    uint64_t value = 0u;            // resource_equals, on_enter, on_exit: the value compared; on_change: the last
    bool seen = false;              // on_change, on_enter, on_exit: the memory of the run before
    uint32_t first_child = 0u;      // combinators: index of the first child in the node list
    uint32_t children = 0u;         // combinators: number of children
};

/**
 * A condition as a module writes it: the nodes of its tree, the root first, the children of a combinator by index
 * into this list. run_if copies it into the table.
 */
struct RunCondition {
    ase::containers::Vector<RunConditionNode> nodes;
};

/** One condition bound to one system, with the dt owed to that system since its last tick. */
struct RunConditionEntry {
    uint32_t system_hash = 0u;  // entt::hashed_string of the system's name()
    uint32_t root = 0u;         // index of the condition's root in the table's node list
    float owed_dt = 0.0f;       // s - dt of the runs since the system last ticked, handed to it in its next tick
    uint64_t admitted = 0u;     // runs the system ticked in
    uint64_t held = 0u;         // runs the condition held it back in
};

/** The value the system cache holds for a system no condition is bound to. */
inline constexpr uint32_t RUN_CONDITION_NONE = UINT32_MAX;

/**
 * The run conditions of one App, in the registry context. entries holds them in the order they were bound, nodes the
 * trees of all of them; bound maps a system object, once seen, to its entry or to RUN_CONDITION_NONE, so a system is
 * looked up by name once and then by its address.
 */
struct RunConditionTable {
    ase::containers::Vector<RunConditionEntry> entries;
    ase::containers::Vector<RunConditionNode> nodes;
    ase::containers::HashMap<const System*, uint32_t> bound;
};

namespace detail {

/** Ask the node at `index` of `nodes`. */
inline bool ask_node(Registry& registry, ase::containers::Vector<RunConditionNode>& nodes, uint32_t index) {
    RunConditionNode& node = nodes[index];
    return node.ask != nullptr && node.ask(registry, node, nodes);
}

/** Append the nodes of `part` to `into`, its child indices moved by the place it lands at; returns its root index. */
inline uint32_t append_tree(ase::containers::Vector<RunConditionNode>& into, const RunCondition& part) {
    const auto base = static_cast<uint32_t>(into.size());
    for (const RunConditionNode& node : part.nodes) {
        RunConditionNode moved = node;
        moved.first_child += node.children > 0u ? base : 0u;
        into.push_back(moved);
    }
    return base;
}

/** A condition of one leaf node. */
inline RunCondition leaf(RunConditionAsk ask, uint64_t every, uint64_t value) {
    RunCondition condition;
    RunConditionNode node;
    node.ask = ask;
    node.every = every;
    node.value = value;
    condition.nodes.push_back(node);
    return condition;
}

/**
 * A combinator over `parts`: the root first, then one slot per part holding the part's root, then the trees of the
 * parts, so the root's children stand in one contiguous range.
 */
inline RunCondition combine(RunConditionAsk ask, const RunCondition* parts, uint32_t count) {
    RunCondition condition;
    RunConditionNode root;
    root.ask = ask;
    root.first_child = 1u;
    root.children = count;
    condition.nodes.push_back(root);
    for (uint32_t i = 0u; i < count; ++i) {
        condition.nodes.push_back(RunConditionNode{});  // slot of part i, filled below
    }
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t at = append_tree(condition.nodes, parts[i]);
        condition.nodes[1u + i] = condition.nodes[at];
        condition.nodes[at] = RunConditionNode{};  // the root moved into its slot; this place is asked never
    }
    return condition;
}

inline bool ask_always(Registry&, RunConditionNode&, ase::containers::Vector<RunConditionNode>&) {
    return true;
}

inline bool ask_never(Registry&, RunConditionNode&, ase::containers::Vector<RunConditionNode>&) {
    return false;
}

template <typename T>
bool ask_resource_exists(Registry& registry, RunConditionNode&, ase::containers::Vector<RunConditionNode>&) {
    return registry.ctx().contains<T>();
}

template <typename T>
bool ask_resource_equals(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>&) {
    const T* held = registry.ctx().find<T>();
    return held != nullptr && static_cast<uint64_t>(*held) == node.value;
}

template <typename C>
bool ask_any_with(Registry& registry, RunConditionNode&, ase::containers::Vector<RunConditionNode>&) {
    auto view = registry.view<C>();
    return view.begin() != view.end();
}

template <typename C>
bool ask_none_with(Registry& registry, RunConditionNode&, ase::containers::Vector<RunConditionNode>&) {
    auto view = registry.view<C>();
    return view.begin() == view.end();
}

inline bool ask_every_n(Registry&, RunConditionNode& node, ase::containers::Vector<RunConditionNode>&) {
    const uint64_t run = node.counter;
    ++node.counter;
    return node.every <= 1u || run % node.every == 0u;
}

inline bool ask_run_once(Registry&, RunConditionNode& node, ase::containers::Vector<RunConditionNode>&) {
    const bool first = node.counter == 0u;
    ++node.counter;
    return first;
}

template <typename T>
bool ask_on_change(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>&) {
    const T* held = registry.ctx().find<T>();
    if (held == nullptr) {
        return false;
    }
    const auto now = static_cast<uint64_t>(*held);
    const bool changed = !node.seen || node.value != now;
    node.seen = true;
    node.value = now;
    return changed;
}

template <typename T>
bool ask_on_enter(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>&) {
    const T* held = registry.ctx().find<T>();
    const bool is = held != nullptr && static_cast<uint64_t>(*held) == node.value;
    const bool entered = is && !node.seen;
    node.seen = is;
    return entered;
}

template <typename T>
bool ask_on_exit(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>&) {
    const T* held = registry.ctx().find<T>();
    const bool is = held != nullptr && static_cast<uint64_t>(*held) == node.value;
    const bool left = !is && node.seen;
    node.seen = is;
    return left;
}

inline bool ask_all(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>& nodes) {
    bool yes = true;
    const uint32_t first = node.first_child;
    const uint32_t count = node.children;
    for (uint32_t i = 0u; i < count; ++i) {
        yes = ask_node(registry, nodes, first + i) && yes;  // every child asked, never cut short
    }
    return yes;
}

inline bool ask_any(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>& nodes) {
    bool yes = false;
    const uint32_t first = node.first_child;
    const uint32_t count = node.children;
    for (uint32_t i = 0u; i < count; ++i) {
        yes = ask_node(registry, nodes, first + i) || yes;  // every child asked, never cut short
    }
    return yes;
}

inline bool ask_not(Registry& registry, RunConditionNode& node, ase::containers::Vector<RunConditionNode>& nodes) {
    return !ask_node(registry, nodes, node.first_child);
}

}  // namespace detail

/**
 * @brief  Bind a run condition to the system named `system_name` of `app`.
 * @param  app          the App the system is (or will be) registered with
 * @param  system_name  the name() of the system
 * @param  condition    the condition asked in every run of its schedule
 */
inline void run_if(App& app, const char* system_name, const RunCondition& condition) {
    auto& context = app.registry().ctx();
    if (!context.contains<RunConditionTable>()) {
        context.emplace<RunConditionTable>();
    }
    auto& table = context.get<RunConditionTable>();
    RunConditionEntry entry;
    entry.system_hash = entt::hashed_string::value(system_name);
    entry.root = detail::append_tree(table.nodes, condition);
    table.entries.push_back(entry);
    table.bound.clear();  // a system seen before this binding is looked up again
}

/**
 * @brief  Ask the run condition of `system` for this run of its schedule.
 * @param  registry  the registry of the App, whose context holds the table
 * @param  system    the system about to tick
 * @param  dt        the dt of this run of the schedule
 * @param  run_dt    set to the dt the system is handed when it ticks: dt plus every dt it was held back in
 * @return true when the system ticks in this run; without a condition always true with run_dt = dt
 */
[[nodiscard]] inline bool admit_run(Registry& registry, const System& system, float dt, float& run_dt) {
    run_dt = dt;
    auto* table = registry.ctx().find<RunConditionTable>();
    if (table == nullptr || table->entries.empty()) {
        return true;
    }
    auto found = table->bound.find(&system);
    if (found == table->bound.end()) {
        uint32_t index = RUN_CONDITION_NONE;
        const uint32_t hash = entt::hashed_string::value(system.name());
        for (uint32_t i = 0u; i < static_cast<uint32_t>(table->entries.size()); ++i) {
            if (table->entries[i].system_hash == hash) {
                index = i;
                break;
            }
        }
        found = table->bound.emplace(&system, index).first;
    }
    if (found->second == RUN_CONDITION_NONE) {
        return true;
    }
    RunConditionEntry& entry = table->entries[found->second];
    entry.owed_dt += dt;
    if (!detail::ask_node(registry, table->nodes, entry.root)) {
        ++entry.held;
        return false;
    }
    run_dt = entry.owed_dt;
    entry.owed_dt = 0.0f;
    ++entry.admitted;
    return true;
}

namespace conditions {

/** @brief Always tick (the default of a system without a condition). @return the condition */
[[nodiscard]] inline RunCondition always() {
    return detail::leaf(&detail::ask_always, 0u, 0u);
}

/** @brief Never tick while bound. @return the condition */
[[nodiscard]] inline RunCondition never() {
    return detail::leaf(&detail::ask_never, 0u, 0u);
}

/** @brief Tick while the context holds a resource of type T. @return the condition */
template <typename T>
[[nodiscard]] RunCondition resource_exists() {
    return detail::leaf(&detail::ask_resource_exists<T>, 0u, 0u);
}

/** @brief Tick while the integral or enum context resource T equals `value`. @param value compared @return the condition */
template <typename T>
[[nodiscard]] RunCondition resource_equals(T value) {
    return detail::leaf(&detail::ask_resource_equals<T>, 0u, static_cast<uint64_t>(value));
}

/** @brief Tick while at least one entity carries component C. @return the condition */
template <typename C>
[[nodiscard]] RunCondition any_with_component() {
    return detail::leaf(&detail::ask_any_with<C>, 0u, 0u);
}

/** @brief Tick while no entity carries component C. @return the condition */
template <typename C>
[[nodiscard]] RunCondition none_with_component() {
    return detail::leaf(&detail::ask_none_with<C>, 0u, 0u);
}

/**
 * @brief  Tick in the first run of the schedule and then in every n-th: runs 0, n, 2n, ... The dt of the runs between
 *         is handed to the system in its next tick (admit_run), so it computes the whole time.
 * @param  n  runs of the schedule per tick of the system; 0 and 1 tick every time
 * @return the condition, with its own counter
 */
[[nodiscard]] inline RunCondition every_n_ticks(uint32_t n) {
    return detail::leaf(&detail::ask_every_n, n, 0u);
}

/** @brief Tick in the first run of the schedule only. @return the condition, with its own memory */
[[nodiscard]] inline RunCondition run_once() {
    return detail::leaf(&detail::ask_run_once, 0u, 0u);
}

/**
 * @brief  Tick in each run in which the integral or enum context resource T differs from its value in the run before;
 *         its first appearance counts as a change, its absence as none.
 * @return the condition, with its own memory of the value
 */
template <typename T>
[[nodiscard]] RunCondition on_change() {
    return detail::leaf(&detail::ask_on_change<T>, 0u, 0u);
}

/** @brief Tick in the run in which context resource T became `state`. @param state the state entered @return the condition */
template <typename T>
[[nodiscard]] RunCondition on_enter(T state) {
    return detail::leaf(&detail::ask_on_enter<T>, 0u, static_cast<uint64_t>(state));
}

/** @brief Tick in the run in which context resource T left `state`. @param state the state left @return the condition */
template <typename T>
[[nodiscard]] RunCondition on_exit(T state) {
    return detail::leaf(&detail::ask_on_exit<T>, 0u, static_cast<uint64_t>(state));
}

/**
 * @brief  Tick when both conditions say yes; both are asked in every run, never cut short.
 * @param  first   the first condition
 * @param  second  the second condition
 * @return the combined condition
 */
[[nodiscard]] inline RunCondition all_of(const RunCondition& first, const RunCondition& second) {
    const RunCondition parts[2] = {first, second};
    return detail::combine(&detail::ask_all, parts, 2u);
}

/**
 * @brief  Tick when at least one of the two conditions says yes; both are asked in every run, never cut short.
 * @param  first   the first condition
 * @param  second  the second condition
 * @return the combined condition
 */
[[nodiscard]] inline RunCondition any_of(const RunCondition& first, const RunCondition& second) {
    const RunCondition parts[2] = {first, second};
    return detail::combine(&detail::ask_any, parts, 2u);
}

/** @brief Tick when `condition` says no. @param condition the condition negated @return the negated condition */
[[nodiscard]] inline RunCondition not_condition(const RunCondition& condition) {
    return detail::combine(&detail::ask_not, &condition, 1u);
}

}  // namespace conditions

}  // namespace ase::ecs
