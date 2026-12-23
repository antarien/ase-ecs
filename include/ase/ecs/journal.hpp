#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        journal.hpp
 * @brief       The journal of ase-ecs: the explicit command interface through which a system makes a structural change
 * @description ecs::journal(registry).create(), .destroy(e), .destroy_holders<T>(), .emplace<T>(e, value),
 *              .remove<T>(e), .erase<T>(e) and .clear<T>(),
 *              as Bevy's Commands: the call says in the code that the change waits for the end of the level. On a lane
 *              of a handed level the change is kept in the journal of that lane, and App::run_schedule applies every
 *              journal after the level, in the serial order of the systems, with every listener the change fires
 *              (app.cpp apply_lane_births, apply_lane_journal). Off a lane (a system ticked alone, a route of the
 *              Integration Layer, a test) the same call makes the change at once, so one form serves both.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-18
 * @modified    2026-12-19
 * @version     00.00.00.00004 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY AN EXPLICIT INTERFACE (F2079, ARCH_ASE_SCHEDULE section 6.1a rule 3): the Registry stays the plain EnTT
 * registry, nothing inherits from it and nothing intercepts its methods. A system moved to the journal names the
 * journal at every structural change; a system that still calls registry.create, destroy, emplace or remove in its
 * tick keeps its old treatment: the generated access table (gen_system_access.py) runs it alone, exactly as before.
 *
 * WHAT EACH CALL DOES AT THE LEVEL END:
 * - create: the place the scheduler laid free for the system before the level becomes a live entity, with the
 *   construct listeners of the entity storage; the handle the call returned is that entity. A system that takes more
 *   places than were laid for it gets NullEntity for the rest (the scarcity rule of ARCH_ASE_HUB section 2a: a create
 *   without space is refused, what stands stays untouched), and its next level lays as many as it took.
 * - destroy: the entity and every component go, with every destroy listener, in one walk over the storages for every
 *   entity the level destroyed (destroy.hpp destroy_held).
 * - emplace: the component is laid or replaced (emplace_or_replace), construct or update listener included. The
 *   entry carries the value the system computed at the call, from the state the level started with.
 * - remove, erase: the component goes from its storage, destroy listener included; erase states that it stands.
 * - destroy_holders: every entity that holds the named component at the apply goes with the destroys of the level,
 *   so a mark laid through the journal earlier in the same system is held by then.
 * - drop: every component of the entity goes, the entity stays (destroy.hpp drop_components).
 * - defer: the entities join the batch destroy at the end of Conclusion (destroy_defer.hpp destroy_deferred).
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

#include <ase/ecs/destroy.hpp>
#include <ase/ecs/destroy_defer.hpp>
#include <ase/ecs/entity_handle.hpp>
#include <ase/ecs/registry.hpp>

#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ase::ecs {

/** What a journal entry does when the journal is applied at the level end. */
enum class LaneJournalKind : uint8_t {
    Destroy,  // journal.destroy: the entity and every component go
    Drop,     // journal.drop: every component goes, the entity stays (destroy.hpp drop_components)
    Defer,    // journal.defer: the entity joins the batch destroy at the end of Conclusion (destroy_defer.hpp)
    Remove,   // journal.remove, journal.erase: one component goes
    Create,   // journal.create: a place laid free before the level becomes a live entity
    Emplace,  // journal.emplace: one component is laid on the entity or replaced
    Holders   // journal.destroy_holders: every entity that holds the component at the apply goes
};

/** Lays the component a journal entry carries on its entity; payload holds the bytes of the value the entry carries. */
using LaneJournalApply = void (*)(Registry& registry, Entity entity, const uint8_t* payload);

/**
 * @brief Takes a structural change into the journal of the lane the calling thread ticks a level member on.
 * @param registry The registry whose schedule runs.
 * @param entity The entity the change names.
 * @param kind What the change does when the journal is applied.
 * @return true when the change waits in the journal; false when the thread ticks no handed level and the caller makes
 *         the change itself.
 */
[[nodiscard]] bool lane_journal_take(Registry& registry, Entity entity, LaneJournalKind kind);

/**
 * @brief Takes the removal of one component into the journal of the lane the calling thread ticks a level member on.
 * @param registry The registry whose schedule runs.
 * @param entity The entity whose component goes.
 * @param storage The id of the component's storage (entt::type_hash of the type, as registry.storage names it).
 * @return true when the removal waits in the journal; false off a lane, where the caller removes at once.
 */
[[nodiscard]] bool lane_journal_remove(Registry& registry, Entity entity, uint32_t storage);

/**
 * @brief Takes a create into the journal of the lane: the next place laid free for the ticking system.
 * @param registry The registry whose schedule runs.
 * @param entity Receives the entity the place becomes at the level end, or NullEntity when every place laid for the
 *               system is taken (the create is refused and counted, and the next level lays as many as it took).
 * @return true when the create waits in the journal; false off a lane, where the caller creates at once.
 */
[[nodiscard]] bool lane_journal_create(Registry& registry, Entity& entity);

/**
 * @brief Takes an emplace into the journal of the lane: the entry carries the bytes of the value.
 * @param registry The registry whose schedule runs.
 * @param entity The entity the component is laid on.
 * @param apply Lays the component from the carried bytes at the level end.
 * @param payload The value the entry carries; nullptr with size 0 for a component without data (a tag).
 * @param size The size of the value in bytes.
 * @return true when the emplace waits in the journal; false off a lane, where the caller emplaces at once.
 */
[[nodiscard]] bool lane_journal_emplace(Registry& registry, Entity entity, LaneJournalApply apply, const void* payload,
                                        uint32_t size);

/**
 * @brief Takes the destroy of every holder of one component into the journal of the lane: the holders are read when
 *        the journal is applied, after every entry an earlier call of the same system made, so a mark the system laid
 *        through the journal in this level is held by then.
 * @param registry The registry whose schedule runs.
 * @param storage The id of the component's storage (entt::type_hash of the type, as registry.storage names it).
 * @return true when the destroy waits in the journal; false off a lane, where the caller destroys the holders at once.
 */
[[nodiscard]] bool lane_journal_holders(Registry& registry, uint32_t storage);

namespace internal {

/** Lays a T from the bytes a journal entry carries; a tag carries none. */
template <typename T>
void journal_apply_emplace(Registry& registry, Entity entity, const uint8_t* payload) {
    if constexpr (std::is_empty_v<T>) {
        (void)payload;
        registry.emplace_or_replace<T>(entity);
    } else {
        T value{};
        std::memcpy(&value, payload, sizeof(T));
        registry.emplace_or_replace<T>(entity, value);
    }
}

}  // namespace internal

/**
 * @brief The journal of one registry: every structural change of a system goes through it.
 *
 * It holds only the registry it was made for and is made at the call: ecs::journal(registry).destroy(e).
 */
class Journal {
public:
    explicit Journal(Registry& registry) noexcept : registry_(registry) {}

    /**
     * @brief Creates an entity at the level end (at once off a lane).
     * @return The entity, valid from the level end on; NullEntity when the places laid for the system are taken, or,
     *         off a lane, when no free place stands to be taken again and the storage reached the entity mask.
     */
    [[nodiscard]] Entity create() {
        Entity entity = NullEntity;
        if (lane_journal_create(registry_, entity)) {
            return entity;
        }
        // NO CREATE PAST THE ENTITY MASK OFF A LANE EITHER (ARCH_ASE_HUB section 2a; the godot adapter acceptance run
        // of 2026-12-19 22:03 aborted in entity_at from PhytomerHubSkySyncSystem): EnTT appends a new place only when
        // no free one stands, and aborts once that place reaches the mask, so the create is refused there and what
        // stands stays untouched, as lay_free_places refuses on a lane
        const auto& live = registry_.storage<Registry::entity_type>();
        if (live.free_list() == live.size() &&
            live.size() >= static_cast<size_t>(entt::entt_traits<Registry::entity_type>::entity_mask)) {
            return NullEntity;
        }
        return registry_.create();
    }

    /**
     * @brief Destroys an entity and every component of it at the level end (at once off a lane).
     * @param entity A valid entity.
     */
    void destroy(Entity entity) {
        if (!lane_journal_take(registry_, entity, LaneJournalKind::Destroy)) {
            destroy_held(registry_, &entity, &entity + 1);
        }
    }

    /**
     * @brief Destroys every entity of [first, last) at the level end (at once off a lane), the batch form of a cleanup
     *        system (WRFL_ASE_DEFERRED_DELETION, In the Parallel Schedule).
     * @param first An iterator to the first entity of the range; the range may be a view of the registry.
     * @param last An iterator past the last entity of the range.
     */
    template <typename It>
    void destroy(It first, It last) {
        if (first == last) {
            return;
        }
        if (!lane_journal_take(registry_, *first, LaneJournalKind::Destroy)) {
            destroy_held(registry_, first, last);
            return;
        }
        for (++first; first != last; ++first) {
            (void)lane_journal_take(registry_, *first, LaneJournalKind::Destroy);
        }
    }

    /**
     * @brief Destroys every entity that holds T at the level end (at once off a lane): the journal form of a mark and
     *        its batch destroy (WRFL_ASE_DEFERRED_DELETION, In the Parallel Schedule).
     *
     * The range form of destroy copies its range at the call, so on a lane it misses a mark the same system laid
     * through journal.emplace a moment before: that mark stands only at the level end. This call names the mark, not
     * the range: the holders are read at the apply, after every earlier entry of the same system, so every mark it
     * laid in this level is held, and the marked entities go in the same pass as off a lane. A system that marks
     * entities other than the one its walk stands on (a merge, a reduction) destroys them this way.
     */
    template <typename T>
    void destroy_holders() {
        if (lane_journal_holders(registry_, entt::type_hash<T>::value())) {
            return;
        }
        const auto holders = registry_.view<T>();
        destroy_held(registry_, holders.begin(), holders.end());
    }

    /**
     * @brief Takes every component from an entity at the level end and leaves the entity (at once off a lane).
     * @param entity A valid entity.
     */
    void drop(Entity entity) {
        if (!lane_journal_take(registry_, entity, LaneJournalKind::Drop)) {
            drop_components(registry_, entity);
        }
    }

    /**
     * @brief Hands every entity of [first, last) to the batch destroy at the end of Conclusion; on a lane the handover
     *        itself waits for the level end, so the handover storage is never grown beside the other lanes.
     * @param first An iterator to the first entity of the range; the range may be a view of the registry.
     * @param last An iterator past the last entity of the range.
     */
    template <typename It>
    void defer(It first, It last) {
        if (first == last) {
            return;
        }
        if (!lane_journal_take(registry_, *first, LaneJournalKind::Defer)) {
            destroy_defer(registry_, first, last);
            return;
        }
        for (++first; first != last; ++first) {
            (void)lane_journal_take(registry_, *first, LaneJournalKind::Defer);
        }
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
        if (!lane_journal_emplace(registry_, entity, &internal::journal_apply_emplace<T>, &value,
                                  static_cast<uint32_t>(sizeof(T)))) {
            registry_.emplace_or_replace<T>(entity, value);
        }
    }

    /**
     * @brief Lays a component with its zero defaults, or a tag, on an entity at the level end (at once off a lane).
     * @param entity The entity the component is laid on.
     */
    template <typename T>
    void emplace(Entity entity) {
        if constexpr (std::is_empty_v<T>) {
            if (!lane_journal_emplace(registry_, entity, &internal::journal_apply_emplace<T>, nullptr, 0u)) {
                registry_.emplace_or_replace<T>(entity);
            }
        } else {
            emplace<T>(entity, T{});
        }
    }

    /**
     * @brief Removes a component from an entity at the level end, if it holds one (at once off a lane).
     * @param entity The entity whose component goes.
     */
    template <typename T>
    void remove(Entity entity) {
        if (!lane_journal_remove(registry_, entity, entt::type_hash<T>::value())) {
            registry_.remove<T>(entity);
        }
    }

    /**
     * @brief Removes a component the entity holds, at the level end (at once off a lane).
     * @param entity The entity whose component goes; it holds the component when the call is made.
     */
    template <typename T>
    void erase(Entity entity) {
        if (!lane_journal_remove(registry_, entity, entt::type_hash<T>::value())) {
            registry_.erase<T>(entity);
        }
    }

    /**
     * @brief Removes the component from every entity that holds it, at the level end (at once off a lane): the journal
     *        form of registry.clear<T>(), the reset of a per-pass mark or bridge (F2079 4.3).
     *
     * On a lane every holder gets one removal entry, taken from the state the level started with; the entries apply
     * after the level in the serial order of the systems, so a reader of the same level still sees the old holders and
     * a writer that lays the component again in the same level wins when its system comes later in that order. Off a
     * lane the storage is cleared at once.
     */
    template <typename T>
    void clear() {
        const auto holders = registry_.view<T>();
        auto it = holders.begin();
        const auto end = holders.end();
        if (it == end) {
            return;
        }
        const uint32_t storage = entt::type_hash<T>::value();
        if (!lane_journal_remove(registry_, *it, storage)) {
            registry_.clear<T>();
            return;
        }
        for (++it; it != end; ++it) {
            (void)lane_journal_remove(registry_, *it, storage);
        }
    }

private:
    Registry& registry_;
};

/**
 * @brief The journal of a registry, made at the call.
 * @param registry The registry whose structural changes the journal keeps.
 * @return The journal; every change through it waits for the end of the level on a lane.
 */
[[nodiscard]] inline Journal journal(Registry& registry) noexcept {
    return Journal{registry};
}

}  // namespace ase::ecs
