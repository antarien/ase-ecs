#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        journal_bulk.hpp
 * @brief       journal_bulk - the journal of one tick that resolves its pass, lane and birth slice once
 * @description A system that keeps many creates and emplaces for the level end in one tick (GisTrrMcroHndSynSystem
 *              lays a request of six rows for every waiting terrain row) paid for each entry the lookup of the pass in
 *              the registry's context, the scan of the lanes for the calling thread and, for a create, the lookup of
 *              its birth slice (kernel budget run 1797883733: create 170 to 200 ns, emplace 40 to 79 ns per call).
 *              JournalBulk resolves the three once, when the tick makes it, and every entry it takes goes through the
 *              same code in app.cpp a single call goes through: the journal a batch leaves is the journal the single
 *              calls leave, entry for entry and byte for byte (register P1226, F2079 4.3).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    state/lifecycle
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-21
 * @modified    2026-12-24
 * @version     00.00.01.00005 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * THE LANES STAY STATE OF THE PASS (app.cpp ParallelPass, level_lane.hpp, F2079 point 4). The handle holds no state of
 * its own: it names the pass in the registry's context, the lane the calling thread ticks on and the member's slice of
 * free places, as the lookups of a single call find them at that moment. It lives on the stack of one tick and is
 * never kept past it, never in a component and never per thread: a tick_member sets the lane slot before the tick and
 * clears it after, so a handle made inside the tick names exactly the lane the single calls would find there.
 *
 * WHY A FILE OF ITS OWN, AND NOT journal.hpp: journal.hpp is included by every system that keeps its structural changes
 * for the level end, and a change there compiles all of them again. A system that keeps many entries in one tick
 * includes this file, as journal_release.hpp is included by the systems that release a left batch.
 *
 * OFF A LANE nothing is resolved: every entry goes through ecs::journal(registry), which makes the change at once,
 * with the refusal at the entity mask that path carries.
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
#include <ase/ecs/journal.hpp>
#include <ase/ecs/registry.hpp>

#include <cstdint>
#include <type_traits>

namespace ase::ecs {

/** What names the parallel pass of app.cpp, one per pass, named here without its form. */
struct LaneJournalPass;

/**
 * The slot of one lane that names the slice of free places app.cpp laid for the member it ticks, written by that lane
 * alone when its member makes its hold, named here without its form.
 */
struct LaneJournalSlice;

/**
 * The pass, the lane and the slot of the birth slice of the calling member, resolved once in its tick. lane is 0 off
 * a lane, and then pass and slice are nullptr; the slot names no slice for a member that holds none (its creates are
 * refused and counted, as a single call refuses them).
 */
struct LaneJournalHold {
    LaneJournalPass* pass = nullptr;
    LaneJournalSlice* slice = nullptr;
    uint32_t lane = 0u;
};

/**
 * @brief Resolves the pass, the lane and the birth slice of the member the calling thread ticks.
 * @param registry The registry whose schedule runs.
 * @return The hold; its lane is 0 when the thread ticks no handed level member.
 */
[[nodiscard]] LaneJournalHold lane_journal_hold(Registry& registry);

/**
 * @brief Takes a create into the journal of a held lane, as lane_journal_create takes it.
 * @param registry The registry whose schedule runs.
 * @param hold A hold with a lane, made in the same tick.
 * @param entity Receives the entity the place becomes at the level end, or NullEntity when the create is refused.
 * @return Always true: the create waits in the journal or was refused there.
 */
[[nodiscard]] bool lane_journal_create_held(Registry& registry, const LaneJournalHold& hold, Entity& entity);

/**
 * @brief Takes an emplace into the journal of a held lane, as lane_journal_emplace takes it.
 * @param hold A hold with a lane, made in the same tick.
 * @param entity The entity the component is laid on.
 * @param apply Lays the component from the carried bytes at the level end.
 * @param payload The value the entry carries; nullptr with size 0 for a component without data (a tag).
 * @param size The size of the value in bytes.
 * @return Always true: the emplace waits in the journal.
 */
[[nodiscard]] bool lane_journal_emplace_held(const LaneJournalHold& hold, Entity entity, LaneJournalApply apply,
                                             const void* payload, uint32_t size);

/**
 * @brief Takes a create and the emplace of its first components into the journal of a held lane as ONE entry
 *        (register P1501): the entity is made live with the births of the level end and the components are laid
 *        where the entry stands, as a create followed by an emplace of the same entity would lay them.
 * @param registry The registry whose schedule runs.
 * @param hold A hold with a lane, made in the same tick.
 * @param entity Receives the entity the place becomes at the level end, or NullEntity when the create is refused;
 *               a refused create lays nothing.
 * @param apply Lays the components from the carried bytes at the level end.
 * @param payload The packed values the entry carries.
 * @param size The size of the packed values in bytes.
 * @return Always true: the create waits in the journal or was refused there.
 */
[[nodiscard]] bool lane_journal_create_emplace_held(Registry& registry, const LaneJournalHold& hold, Entity& entity,
                                                    LaneJournalApply apply, const void* payload, uint32_t size);

/**
 * @brief Takes a create and its first components into the birth block of a held lane (register P1508), as
 *        lane_journal_create_emplace_held takes them into one entry: the first birth of a tick keeps the entry.
 * @return Always true: the create waits in the block or was refused there, and then nothing is laid.
 */
[[nodiscard]] bool lane_journal_create_block_held(Registry& registry, const LaneJournalHold& hold, Entity& entity,
                                                  LaneJournalApply apply, const void* payload, uint32_t size);

/**
 * @brief Takes a removal into the journal of a held lane, as lane_journal_remove takes it (register P1288).
 * @param hold A hold with a lane, made in the same tick.
 * @param entity The entity the component is taken from at the level end.
 * @param storage The type hash of the component's storage.
 * @return Always true: the removal waits in the journal.
 */
[[nodiscard]] bool lane_journal_remove_held(const LaneJournalHold& hold, Entity entity, uint32_t storage);

namespace internal {

/** The bytes a component takes in a packed record of JournalBulk::emplace_all: a tag takes none. */
template <typename T>
inline constexpr uint32_t journal_packed_size = std::is_empty_v<T> ? 0u : static_cast<uint32_t>(sizeof(T));

/** Whether the journal may carry a component: plain data only (INST_ASE_ECS: components are POD). */
template <typename T>
inline constexpr bool journal_plain = std::is_trivially_copyable_v<T>;

/**
 * Lays the four components of one packed record on its entity at the level end, in the order they were packed
 * (register P1380): one journal entry stands for all of them, so the record is kept and walked once.
 */
template <typename A, typename B, typename C, typename D>
void journal_apply_four(Registry& registry, Entity entity, const uint8_t* payload) {
    const uint8_t* at = payload;
    journal_apply_emplace<A>(registry, entity, at);
    at += journal_packed_size<A>;
    journal_apply_emplace<B>(registry, entity, at);
    at += journal_packed_size<B>;
    journal_apply_emplace<C>(registry, entity, at);
    at += journal_packed_size<C>;
    journal_apply_emplace<D>(registry, entity, at);
}

/**
 * Lays one component on its entity and takes another off it at the level end, in that order (register P1386): one
 * journal entry stands for both, and the removal fires the destroy listeners of its storage as a Remove entry would.
 */
template <typename A, typename R>
void journal_apply_emplace_remove(Registry& registry, Entity entity, const uint8_t* payload) {
    journal_apply_emplace<A>(registry, entity, payload);
    registry.remove<R>(entity);
}

/** Lays the five components of one packed record on its entity at the level end, as journal_apply_four lays four. */
template <typename A, typename B, typename C, typename D, typename E>
void journal_apply_five(Registry& registry, Entity entity, const uint8_t* payload) {
    journal_apply_four<A, B, C, D>(registry, entity, payload);
    journal_apply_emplace<E>(registry, entity,
                             payload + journal_packed_size<A> + journal_packed_size<B> + journal_packed_size<C> +
                                 journal_packed_size<D>);
}

}  // namespace internal

/**
 * @brief The journal of one tick with its lane resolved once: create and emplace as ecs::journal offers them.
 *
 * Made at the top of a tick that keeps many entries, used inside that tick only: ecs::journal_bulk(registry).
 */
class JournalBulk {
public:
    explicit JournalBulk(Registry& registry) : registry_(registry), hold_(lane_journal_hold(registry)) {}

    /**
     * @brief Creates an entity at the level end (at once off a lane).
     * @return The entity, valid from the level end on; NullEntity when the places laid for the system are taken, or,
     *         off a lane, when the storage reached the entity mask.
     */
    [[nodiscard]] Entity create() {
        /* OFF A LANE STRAIGHT ON THE REGISTRY (register P1798, AC-AVT-ECS-0007): the hold resolved lane 0 for this tick,
         * and Journal::create looked ParallelPass and the lane up again for every row of a create_all before it made
         * the entity at once; GisTrrMcroHndSynSystem tops F2 at 303 us. The mask refusal stays as Journal::create
         * keeps it (ARCH_ASE_HUB section 2a): a create without a free place at the entity mask is refused. */
        if (hold_.lane == 0u) {
            const auto& live = registry_.storage<Registry::entity_type>();
            const bool at_mask = live.free_list() == live.size() &&
                                 live.size() >= static_cast<size_t>(entt::entt_traits<Registry::entity_type>::entity_mask);
            return at_mask ? NullEntity : registry_.create();
        }
        Entity entity = NullEntity;
        (void)lane_journal_create_held(registry_, hold_, entity);
        return entity;
    }

    /**
     * @brief Lays a component on an entity or replaces it, at the level end (at once off a lane).
     * @param entity The entity the component is laid on.
     * @param value The component, computed now from the state the level started with.
     */
    template <typename T>
    void emplace(Entity entity, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>,
                      "a component the journal carries is plain data (INST_ASE_ECS: components are POD)");
        /* OFF A LANE STRAIGHT ON THE REGISTRY (register P1786, AC-AVT-ECS-0007): the hold resolved lane 0 for this
         * tick, and Journal::emplace looked ParallelPass and the lane up again on every call before it laid the value
         * the same way; a create_all of five parts paid six lookups per row, create_us=1166 for 1920 rows of
         * GisTrrMcroHndSynSystem in the kernel budget run of 2026-12-24 10:19. */
        if (hold_.lane == 0u) {
            registry_.emplace_or_replace<T>(entity, value);
            return;
        }
        (void)lane_journal_emplace_held(hold_, entity, &internal::journal_apply_emplace<T>, &value,
                                        static_cast<uint32_t>(sizeof(T)));
    }

    /**
     * @brief Lays a component with its zero defaults, or a tag, on an entity at the level end (at once off a lane).
     * @param entity The entity the component is laid on.
     */
    template <typename T>
    void emplace(Entity entity) {
        if constexpr (std::is_empty_v<T>) {
            if (hold_.lane == 0u) {  // off a lane straight on the registry, as the value form (P1786)
                registry_.emplace_or_replace<T>(entity);
                return;
            }
            (void)lane_journal_emplace_held(hold_, entity, &internal::journal_apply_emplace<T>, nullptr, 0u);
        } else {
            emplace<T>(entity, T{});
        }
    }

    /**
     * @brief Lays four components or tags on one entity at the level end as ONE journal record (register P1380); off
     *        a lane each is laid at once, as emplace lays it.
     * @param entity The entity the components are laid on.
     * @param a The first component, computed now from the state the level started with; a tag is passed as {}.
     * @param b The second component.
     * @param c The third component.
     * @param d The fourth component.
     */
    template <typename A, typename B, typename C, typename D>
    void emplace_all(Entity entity, const A& a, const B& b, const C& c, const D& d) {
        static_assert(internal::journal_plain<A> && internal::journal_plain<B> && internal::journal_plain<C> &&
                          internal::journal_plain<D>,
                      "a component the journal carries is plain data (INST_ASE_ECS: components are POD)");
        if (hold_.lane == 0u) {
            emplace_one<A>(entity, a);
            emplace_one<B>(entity, b);
            emplace_one<C>(entity, c);
            emplace_one<D>(entity, d);
            return;
        }
        constexpr uint32_t total = internal::journal_packed_size<A> + internal::journal_packed_size<B> +
                                   internal::journal_packed_size<C> + internal::journal_packed_size<D>;
        uint8_t packed[total == 0u ? 1u : total] = {};
        uint32_t offset = 0u;
        pack<A>(packed, offset, a);
        pack<B>(packed, offset, b);
        pack<C>(packed, offset, c);
        pack<D>(packed, offset, d);
        (void)lane_journal_emplace_held(hold_, entity, &internal::journal_apply_four<A, B, C, D>, packed, total);
    }

    /**
     * @brief Lays five components or tags on one entity at the level end as ONE journal record, as the four of
     *        emplace_all are laid (register P1380).
     * @param entity The entity the components are laid on.
     * @param a The first component; a tag is passed as {}.
     * @param b The second component.
     * @param c The third component.
     * @param d The fourth component.
     * @param e The fifth component.
     */
    template <typename A, typename B, typename C, typename D, typename E>
    void emplace_all(Entity entity, const A& a, const B& b, const C& c, const D& d, const E& e) {
        static_assert(internal::journal_plain<A> && internal::journal_plain<B> && internal::journal_plain<C> &&
                          internal::journal_plain<D> && internal::journal_plain<E>,
                      "a component the journal carries is plain data (INST_ASE_ECS: components are POD)");
        if (hold_.lane == 0u) {
            emplace_all<A, B, C, D>(entity, a, b, c, d);
            emplace_one<E>(entity, e);
            return;
        }
        constexpr uint32_t total = internal::journal_packed_size<A> + internal::journal_packed_size<B> +
                                   internal::journal_packed_size<C> + internal::journal_packed_size<D> +
                                   internal::journal_packed_size<E>;
        uint8_t packed[total == 0u ? 1u : total] = {};
        uint32_t offset = 0u;
        pack<A>(packed, offset, a);
        pack<B>(packed, offset, b);
        pack<C>(packed, offset, c);
        pack<D>(packed, offset, d);
        pack<E>(packed, offset, e);
        (void)lane_journal_emplace_held(hold_, entity, &internal::journal_apply_five<A, B, C, D, E>, packed, total);
    }

    /**
     * @brief Creates an entity and lays four components or tags on it as ONE journal entry (register P1501): a
     *        system that makes a request per row keeps one entry for it instead of a create and an emplace_all. Off a
     *        lane the entity is created and the four are laid at once, as create and emplace_all lay them.
     * @param a The first component; a tag is passed as {}.
     * @param b The second component.
     * @param c The third component.
     * @param d The fourth component.
     * @return The entity, valid from the level end on; NullEntity when the create is refused, and then nothing is laid.
     */
    template <typename A, typename B, typename C, typename D>
    [[nodiscard]] Entity create_all(const A& a, const B& b, const C& c, const D& d) {
        static_assert(internal::journal_plain<A> && internal::journal_plain<B> && internal::journal_plain<C> &&
                          internal::journal_plain<D>,
                      "a component the journal carries is plain data (INST_ASE_ECS: components are POD)");
        if (hold_.lane == 0u) {
            const Entity entity = create();
            if (entity != NullEntity) emplace_all<A, B, C, D>(entity, a, b, c, d);
            return entity;
        }
        return born_four(&lane_journal_create_emplace_held, a, b, c, d);
    }

    /**
     * @brief Creates an entity and lays five components or tags on it as ONE journal entry, as create_all lays four.
     * @param a The first component; a tag is passed as {}.
     * @param b The second component.
     * @param c The third component.
     * @param d The fourth component.
     * @param e The fifth component.
     * @return The entity, valid from the level end on; NullEntity when the create is refused, and then nothing is laid.
     */
    template <typename A, typename B, typename C, typename D, typename E>
    [[nodiscard]] Entity create_all(const A& a, const B& b, const C& c, const D& d, const E& e) {
        static_assert(internal::journal_plain<A> && internal::journal_plain<B> && internal::journal_plain<C> &&
                          internal::journal_plain<D> && internal::journal_plain<E>,
                      "a component the journal carries is plain data (INST_ASE_ECS: components are POD)");
        if (hold_.lane == 0u) {
            const Entity entity = create();
            if (entity != NullEntity) emplace_all<A, B, C, D, E>(entity, a, b, c, d, e);
            return entity;
        }
        return born_five(&lane_journal_create_emplace_held, a, b, c, d, e);
    }

    /**
     * @brief Creates an entity and lays four components or tags on it in the BIRTH BLOCK of this tick (register
     *        P1508): every create_block of one tick joins ONE journal entry. The births are made live in the order
     *        they were taken; their parts are laid where the first birth stands, before the entries kept behind it,
     *        so no entry between two births may touch the storages they carry. Off a lane it is create_all.
     * @return The entity, valid from the level end on; NullEntity when the create is refused, and then nothing is laid.
     */
    template <typename A, typename B, typename C, typename D>
    [[nodiscard]] Entity create_block(const A& a, const B& b, const C& c, const D& d) {
        if (hold_.lane == 0u) return create_all<A, B, C, D>(a, b, c, d);  // which also asserts plain data
        return born_four(&lane_journal_create_block_held, a, b, c, d);
    }

    /** @brief Creates an entity with five components or tags in the birth block of this tick, as create_block lays four. */
    template <typename A, typename B, typename C, typename D, typename E>
    [[nodiscard]] Entity create_block(const A& a, const B& b, const C& c, const D& d, const E& e) {
        if (hold_.lane == 0u) return create_all<A, B, C, D, E>(a, b, c, d, e);
        return born_five(&lane_journal_create_block_held, a, b, c, d, e);
    }

    /**
     * @brief Lays A on an entity and takes R off it in ONE journal record (register P1386): a row that changes its
     *        state lays its new part and leaves its old one with one lane entry instead of two. Off a lane both land
     *        at once, as emplace and remove would land them.
     * @param entity The entity A is laid on and R taken from.
     * @param value The value of A.
     */
    template <typename A, typename R>
    void emplace_remove(Entity entity, const A& value) {
        static_assert(!std::is_empty_v<A> && internal::journal_plain<A>,
                      "emplace_remove packs one plain component with a value");
        if (hold_.lane == 0u) {
            emplace<A>(entity, value);
            remove<R>(entity);
            return;
        }
        (void)lane_journal_emplace_held(hold_, entity, &internal::journal_apply_emplace_remove<A, R>, &value,
                                        internal::journal_packed_size<A>);
    }

    /**
     * @brief Takes a component off an entity at the level end (at once off a lane), as ecs::journal removes it.
     * @param entity The entity the component is taken from.
     */
    template <typename T>
    void remove(Entity entity) {
        if (hold_.lane == 0u) {  // off a lane straight on the registry, as Journal::remove lands it there (P1786)
            registry_.remove<T>(entity);
            return;
        }
        (void)lane_journal_remove_held(hold_, entity, entt::type_hash<T>::value());
    }

private:
    // one component of emplace_all off a lane: a tag through the emplace without a value
    template <typename T>
    void emplace_one(Entity entity, const T& value) {
        if constexpr (std::is_empty_v<T>) {
            (void)value;
            emplace<T>(entity);
        } else {
            emplace<T>(entity, value);
        }
    }

    // one component of a packed record into its bytes: a tag takes none, the next component starts behind the last
    template <typename T>
    static void pack(uint8_t* packed, uint32_t& offset, const T& value) {
        if constexpr (!std::is_empty_v<T>) {
            std::memcpy(packed + offset, &value, sizeof(T));
        }
        offset += internal::journal_packed_size<T>;
    }

    // a create on a lane with its four parts packed, kept by the entry of create_all or the birth block of create_block
    template <typename A, typename B, typename C, typename D>
    Entity born_four(decltype(&lane_journal_create_block_held) keep, const A& a, const B& b, const C& c, const D& d) {
        constexpr uint32_t total = internal::journal_packed_size<A> + internal::journal_packed_size<B> +
                                   internal::journal_packed_size<C> + internal::journal_packed_size<D>;
        uint8_t packed[total == 0u ? 1u : total] = {};
        uint32_t offset = 0u;
        pack<A>(packed, offset, a);
        pack<B>(packed, offset, b);
        pack<C>(packed, offset, c);
        pack<D>(packed, offset, d);
        Entity entity = NullEntity;
        (void)keep(registry_, hold_, entity, &internal::journal_apply_four<A, B, C, D>, packed, total);
        return entity;
    }

    // a create on a lane with its five parts packed, kept as born_four keeps four
    template <typename A, typename B, typename C, typename D, typename E>
    Entity born_five(decltype(&lane_journal_create_block_held) keep, const A& a, const B& b, const C& c, const D& d,
                     const E& e) {
        constexpr uint32_t total = internal::journal_packed_size<A> + internal::journal_packed_size<B> +
                                   internal::journal_packed_size<C> + internal::journal_packed_size<D> +
                                   internal::journal_packed_size<E>;
        uint8_t packed[total == 0u ? 1u : total] = {};
        uint32_t offset = 0u;
        pack<A>(packed, offset, a);
        pack<B>(packed, offset, b);
        pack<C>(packed, offset, c);
        pack<D>(packed, offset, d);
        pack<E>(packed, offset, e);
        Entity entity = NullEntity;
        (void)keep(registry_, hold_, entity, &internal::journal_apply_five<A, B, C, D, E>, packed, total);
        return entity;
    }

    Registry& registry_;
    LaneJournalHold hold_;
};

/**
 * @brief Makes the journal of the calling tick with its lane resolved once.
 * @param registry The registry whose schedule runs.
 * @return The journal; it lives on the stack of the tick and is never kept past it.
 */
[[nodiscard]] inline JournalBulk journal_bulk(Registry& registry) {
    return JournalBulk(registry);
}

}  // namespace ase::ecs
