#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        journal_release.hpp
 * @brief       journal_release - the journal form of releasing a batch whose entities already left every storage
 * @description A system that took the entities of a batch out of every storage they stood in by itself (ase-hub
 *              row_homes_leave walks only the booked homes of a row) still owes the identifiers and the mark that
 *              names the batch. On a lane both go at the level end behind the other destroys of the level, the mark
 *              first and the identifier after it (app.cpp apply_lane_journal); off a lane the identifiers are erased
 *              from the entity storage and the mark is cleared at once, which is all a batch without homes needs. No
 *              call walks the storages of the registry for the batch (registers F2144 and B4352, F2079 4.3).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    state/lifecycle
 * @usecase     usecase:101566 - defer entity destruction
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-19
 * @modified    2026-12-21
 * @version     00.00.00.00003 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY NOT journal.destroy: Journal::destroy(first, last) runs destroy_held, at once off a lane and at the level end on
 * one, which passes over every storage of the registry to find the pools that hold the range (destroy.hpp).
 * HubRowRlsTacSystem left exactly those pools in its step 2 so that no such walk runs (751 storages in the kernel
 * budget run 1797365814); destroying the batch there would bring the walk back for entities that hold nothing but
 * their identifier and the mark of the batch.
 *
 * WHY A FILE OF ITS OWN, AND NOT journal.hpp: journal.hpp is included by every system that keeps its structural changes
 * for the level end, and a change there compiles all of them again; a system that releases a left batch includes this
 * file. It holds the two forms of that release and no constant, as destroy_defer.hpp records for its own:
 * journal_release for a mark that names the batch alone, journal_release_part for a mark that keeps other entities as
 * well (HubHostValRlsSystem: the value rows a waiting head holds stay on HUB_HOST_VAL, F2079).
 *
 * WHAT STAYS THE SAME
 *
 * - on a lane every entity of the batch is an entry of the journal that names its mark: at the level end it leaves the
 *   mark and then the entity storage, so the on_destroy<Entity> listeners of the hub managers run as on every
 *   destroy path; an entity another system of the level laid a component on through the journal goes with the destroys
 *   that ask every storage, since it holds one again
 * - off a lane the entity storage erases the identifiers, firing the same listeners, and the mark empties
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

namespace ase::ecs {

/**
 * @brief Keeps the release of one entity that left every storage but the entity storage and its mark for the level end.
 * @param registry The registry whose schedule runs.
 * @param entity The entity to release.
 * @param mark The one storage besides the entity storage that still holds it.
 * @return True if the calling thread ticks a member of a level and the release was kept; false off a lane.
 */
[[nodiscard]] bool lane_journal_release(Registry& registry, Entity entity, Registry::common_type& mark);

/**
 * @brief Releases a batch whose entities left every storage but the entity storage and the mark of the batch: at the
 *        level end on a lane, at once off a lane.
 * @param registry The registry whose schedule runs.
 * @param mark The storage that names the batch; it holds exactly the entities of [first, last).
 * @param first An iterator to the first entity of the batch, read before any storage lost a member of it.
 * @param last An iterator past the last entity of the batch.
 */
template <typename Mark, typename It>
void journal_release(Registry& registry, Mark& mark, It first, It last) {
    if (first == last) {
        return;
    }
    if (lane_journal_release(registry, *first, mark)) {
        for (++first; first != last; ++first) {
            (void)lane_journal_release(registry, *first, mark);
        }
        return;
    }
    auto& entities = registry.storage<Entity>();
    for (; first != last; ++first) {
        if (entities.contains(*first)) {
            entities.erase(*first);
        }
    }
    mark.clear();
}

/**
 * @brief Releases a batch whose entities left every storage but the entity storage and a mark that also names entities
 *        outside the batch: at the level end on a lane, at once off a lane. Only the batch leaves the mark.
 * @param registry The registry whose schedule runs.
 * @param mark The storage that names the batch and the entities that stay; it holds every entity of [first, last).
 * @param first An iterator to the first entity of the batch, read before any storage lost a member of it; the range is
 *        never the mark itself, which loses the batch.
 * @param last An iterator past the last entity of the batch.
 */
template <typename Mark, typename It>
void journal_release_part(Registry& registry, Mark& mark, It first, It last) {
    if (first == last) {
        return;
    }
    if (lane_journal_release(registry, *first, mark)) {
        for (It next = first; ++next != last;) {
            (void)lane_journal_release(registry, *next, mark);
        }
        return;
    }
    auto& entities = registry.storage<Entity>();
    for (It at = first; at != last; ++at) {
        if (entities.contains(*at)) {
            entities.erase(*at);
        }
    }
    mark.remove(first, last);
}

}  // namespace ase::ecs
