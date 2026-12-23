/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        level_plan.cpp
 * @brief       LevelPlan - conflict test and level assignment of the systems of one schedule
 * @description The sets of every system are taken from its generated access row and sorted, so the conflict test
 *              of two systems is a merge of sorted hashes. The level of system j is one above the highest level of
 *              every earlier system i that conflicts with it or that it must run after (run_after); the plan then
 *              lists the systems level by level, serial order inside a level. Built once per set of systems of a
 *              schedule (F2079). Internal implementation detail of ase-ecs.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation/algorithm
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-17
 * @modified    2026-12-21
 * @version     00.01.14.00004 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * CORE INFRASTRUCTURE IMPLEMENTATION COMPLIANCE
 *
 * [ ] NOT an ECS System implementation
 * [ ] Layer dependencies correct (L0: no ASE deps, L1: L0 only)
 * [ ] Own header included FIRST
 * [ ] No global mutable state
 * [ ] No static initialization order fiasco
 * [ ] Thread-safe implementations (pure or mutex-protected)
 * [ ] All error conditions handled
 * [ ] No exceptions thrown (use Result<T> pattern)
 * [ ] Implementation details in anonymous namespace
 * [ ] No inline implementations of template specializations here
 * [ ] Platform-specific code isolated and documented
 * [ ] Performance-critical code profiled and optimized
 */

#include <ase/ecs/internal/level_plan.hpp>

#include <entt/core/hashed_string.hpp>

#include <algorithm>

namespace ase::ecs::internal {

namespace {

/** Takes one hash out of a sorted run; whether it stood there. */
bool take(ase::containers::Vector<uint32_t>& run, uint32_t name) {
    const auto at = std::lower_bound(run.begin(), run.end(), name);
    if (at == run.end() || *at != name) {
        return false;
    }
    run.erase(at);
    return true;
}

/** Whether two sorted runs of hashes share one. */
bool meet(const ase::containers::Vector<uint32_t>& a, const ase::containers::Vector<uint32_t>& b) noexcept {
    size_t i = 0u;
    size_t j = 0u;
    while (i < a.size() && j < b.size()) {
        if (a[i] == b[j]) {
            return true;
        }
        if (a[i] < b[j]) {
            ++i;
        } else {
            ++j;
        }
    }
    return false;
}

/** The sorted hashes of one run of the pool. */
ase::containers::Vector<uint32_t> run_of(const uint32_t* pool, uint32_t first, uint32_t count) {
    ase::containers::Vector<uint32_t> run(pool + first, pool + first + count);
    std::sort(run.begin(), run.end());
    return run;
}

LevelPlanSets sets_of(const LevelPlanInput& input, const uint32_t* pool) {
    LevelPlanSets sets;
    if (input.row == nullptr || input.conditioned || (input.row->flags & ACCESS_EXCLUSIVE) != 0u) {
        sets.alone = true;
        return sets;
    }
    const SystemAccessRow& row = *input.row;
    uint32_t at = row.first;
    sets.reads = run_of(pool, at, row.reads);
    at += row.reads;
    sets.writes = run_of(pool, at, row.writes);
    at += row.writes;
    sets.ctx_reads = run_of(pool, at, row.ctx_reads);
    at += row.ctx_reads;
    sets.ctx_writes = run_of(pool, at, row.ctx_writes);
    at += row.ctx_writes;
    sets.hub_reads = run_of(pool, at, row.hub_reads);
    at += row.hub_reads;
    sets.hub_writes = run_of(pool, at, row.hub_writes);
    sets.hub_read_open = (row.flags & ACCESS_HUB_READ_OPEN) != 0u;
    sets.hub_write_open = (row.flags & ACCESS_HUB_WRITE_OPEN) != 0u;
    sets.alone = false;
    sets.hub_write = (row.flags & (ACCESS_HUB_WRITE | ACCESS_CREATES)) != 0u;
    sets.hub_read = (row.flags & ACCESS_HUB_READ) != 0u;
    sets.creates = (row.flags & ACCESS_CREATES) != 0u;
    const uint32_t entity = static_cast<uint32_t>(entt::hashed_string::value("<entity>"));
    sets.entity_read = take(sets.reads, entity);
    sets.entity_write = take(sets.writes, entity);
    return sets;
}

/**
 * Whether the entity storage keeps two systems apart (F2079, F2089). Two writers of it always: two creators move the
 * one head of its free list, a clear empties it. A creator beside a reader never: App::run_schedule lays free places
 * before the level (lay_free_places), so the create recycles a laid place and grows neither the packed array nor the
 * sparse pages a reader's valid() reads; it writes only the place it takes and the head. A writer that empties the
 * storage (clear) meets every reader.
 */
bool entity_meets(const LevelPlanSets& a, const LevelPlanSets& b) noexcept {
    if (a.entity_write && b.entity_write) {
        return true;
    }
    const LevelPlanSets& writer = a.entity_write ? a : b;
    const LevelPlanSets& other = a.entity_write ? b : a;
    // A DIRECT CREATOR MEETS EVERY JOURNAL CREATOR (B4003, AC-AVT-SKILL-0005): registry.create takes the head of the
    // free list, and tick_runs lays the first birth slice of the level from that head, so both would hand out one
    // place. A create through ecs::journal writes no entity storage on the lane; one through the registry does.
    if (writer.entity_write && writer.creates && other.creates) {
        return true;
    }
    return writer.entity_write && other.entity_read && !writer.creates;
}

/**
 * Whether the hub writes of writer meet the hub use of other (F2079 point 4). TWO WRITERS OF ONE NAMED KEY SHARE A
 * LEVEL (ARCH_ASE_SCHEDULE 6.1a rule 4, B4368): a hub write on a lane waits in the lane journal, and the level end
 * lands the kept writes system by system in their serial place (ase-hub api.cpp lanes_flush), so the key stands as
 * the higher place wrote it. A writer and a reader of one key still part here: the reader of a unit that is not
 * converted reads what the writer before it wrote in the same pass. A writer that writes a key its code does not name
 * meets every hub user; a user that reads or writes a key its code does not name meets every hub writer.
 */
bool hub_meets(const LevelPlanSets& writer, const LevelPlanSets& other) noexcept {
    if (!writer.hub_write || (!other.hub_write && !other.hub_read)) {
        return false;
    }
    if (writer.hub_write_open || other.hub_read_open || other.hub_write_open) {
        return true;
    }
    return meet(writer.hub_writes, other.hub_reads);
}

/** Whether the hub use of writer meets other through a key its code does not name: a named key it never meets. */
bool hub_open_meets(const LevelPlanSets& writer, const LevelPlanSets& other) noexcept {
    if (!writer.hub_write || (!other.hub_write && !other.hub_read)) {
        return false;
    }
    return writer.hub_write_open || other.hub_read_open || other.hub_write_open;
}

/** Whether two systems meet at the entity storage, a component storage or a context entry. */
bool plain_meets(const LevelPlanSets& a, const LevelPlanSets& b) noexcept {
    if (entity_meets(a, b)) {
        return true;
    }
    return meet(a.writes, b.writes) || meet(a.writes, b.reads) || meet(b.writes, a.reads) ||
           meet(a.ctx_writes, b.ctx_writes) || meet(a.ctx_writes, b.ctx_reads) || meet(b.ctx_writes, a.ctx_reads);
}

/**
 * TWO SYSTEMS OF CONVERTED UNITS MEET AT NO NAMED HUB KEY (ARCH_ASE_SCHEDULE 6.1a rules 4 and 5, P1105 B2): each reads
 * the hub of the pass start and keeps its writes in its lane journal for the level end, where ase-hub lanes_flush
 * applies them in the serial place of their systems, so two writers of one key merge by rank and a reader of it reads
 * the start beside them. Only an access the generator could not name (alone, an open hub key) or a storage they share
 * still parts them.
 */
bool converted_conflict(const LevelPlanSets& a, const LevelPlanSets& b) noexcept {
    if (a.alone || b.alone) {
        return true;
    }
    return hub_open_meets(a, b) || hub_open_meets(b, a) || plain_meets(a, b);
}

/** Whether the row of a plan input marks its unit converted. */
bool is_converted(const LevelPlanInput& input) noexcept {
    return input.row != nullptr && (input.row->flags & ACCESS_CONVERTED) != 0u;
}

}  // namespace

bool level_conflict(const LevelPlanSets& a, const LevelPlanSets& b) noexcept {
    if (a.alone || b.alone) {
        return true;
    }
    return hub_meets(a, b) || hub_meets(b, a) || plain_meets(a, b);
}

LevelPlan build_level_plan(const ase::containers::Vector<LevelPlanInput>& inputs, const uint32_t* pool) {
    LevelPlan plan;
    const uint32_t count = static_cast<uint32_t>(inputs.size());
    plan.systems = count;
    plan.sets.reserve(count);
    for (const LevelPlanInput& input : inputs) {
        plan.sets.push_back(sets_of(input, pool));
    }
    plan.level_of.assign(count, 0u);
    uint32_t levels = 0u;
    for (uint32_t j = 0u; j < count; ++j) {
        uint32_t level = 0u;
        const LevelPlanInput& later = inputs[j];
        // a system of a converted unit waits on no run_after edge: its level comes from its access alone
        // (ARCH_ASE_SCHEDULE 6.1a rule 11, P1105 B2); here, in the plan, so a scenario that plants rows sees it
        const bool converted = is_converted(later);
        for (uint32_t i = 0u; i < j; ++i) {
            if (plan.level_of[i] + 1u <= level) {
                continue;  // this edge could not raise the level further
            }
            // a pair of converted systems meets at no named hub key (converted_conflict); every other pair as before
            bool waits = converted && is_converted(inputs[i]) ? converted_conflict(plan.sets[i], plan.sets[j])
                                                              : level_conflict(plan.sets[i], plan.sets[j]);
            if (!waits && !converted) {
                for (uint32_t name : later.after) {
                    if (name == inputs[i].name) {
                        waits = true;
                        break;
                    }
                }
            }
            if (waits) {
                level = plan.level_of[i] + 1u;
            }
        }
        plan.level_of[j] = level;
        if (level + 1u > levels) {
            levels = level + 1u;
        }
    }
    plan.levels = levels;
    plan.level_first.assign(levels + 1u, 0u);
    for (uint32_t j = 0u; j < count; ++j) {
        ++plan.level_first[plan.level_of[j] + 1u];
    }
    for (uint32_t l = 0u; l < levels; ++l) {
        plan.level_first[l + 1u] += plan.level_first[l];
    }
    plan.order.assign(count, 0u);
    ase::containers::Vector<uint32_t> fill(plan.level_first.begin(), plan.level_first.end() - 1);
    for (uint32_t j = 0u; j < count; ++j) {
        plan.order[fill[plan.level_of[j]]++] = j;
    }
    return plan;
}

}  // namespace ase::ecs::internal
