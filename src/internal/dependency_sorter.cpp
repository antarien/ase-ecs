/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        dependency_sorter.cpp
 * @brief       Topological sort for system dependencies
 * @description Orders the systems inside one schedule by their run_after
 *              declarations using Kahn's algorithm, and reports an error when
 *              the declarations form a cycle. Among the ready systems the one
 *              registered first runs next. Dissemination runs in slices of whole
 *              chains, so its chains are laid one behind the other, and two
 *              writers of one hub key keep their rank (lay_chains, register
 *              B4402). A required order needs run_after.
 *              Internal implementation detail of ase-ecs.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @design      DSGN_016
 * @usecase     usecase:100357 - run the tick loop
 * @category    process/computation/algorithm
 * @created     2026-02-01
 * @modified    2026-12-24
 * @version     00.01.13.00068 [feat]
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

#include <ase/ecs/internal/dependency_sorter.hpp>
#include <ase/ecs/internal/system_access.hpp>
#include <ase/log/log.hpp>

#include <entt/core/hashed_string.hpp>

#include <ase/containers/hash_map.hpp>
#include <ase/containers/vector.hpp>

namespace ase::ecs::internal {

namespace {

using Places = ase::containers::Vector<uint32_t>;
using PlaceRows = ase::containers::Vector<ase::containers::Vector<uint32_t>>;

/** The hub keys a generated row writes, without HUB_SPACE_FREE: every create moves that counter by its own amount, so
 * no writer of it lands last, and its rank would join every creator of the schedule into one line. */
Places written_keys(const SystemAccessRow& row, const uint32_t* pool) {
    const uint32_t free_space = static_cast<uint32_t>(entt::hashed_string::value("HUB_SPACE_FREE"));
    const uint32_t first = row.first + row.reads + row.writes + row.ctx_reads + row.ctx_writes + row.hub_reads;
    Places keys;
    for (uint32_t at = 0u; at < row.hub_writes; ++at) {
        if (pool[first + at] != free_space) {
            keys.push_back(pool[first + at]);
        }
    }
    return keys;
}

/** The count hashes of a generated row that begin at offset from its first, one access kind of the row. */
Places row_keys(const SystemAccessRow& row, const uint32_t* pool, uint32_t offset, uint32_t count) {
    Places keys;
    for (uint32_t at = 0u; at < count; ++at) {
        keys.push_back(pool[row.first + offset + at]);
    }
    return keys;
}

}  // namespace

ase::containers::Vector<uint32_t> run_after_chains(
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& deps,
    const ase::containers::Vector<uint32_t>& units) {
    const auto count = static_cast<uint32_t>(units.size());
    Places chain_of(count, 0u);
    for (uint32_t i = 0u; i < count; ++i) {
        chain_of[i] = i;
    }
    const auto chain_root = [&chain_of](uint32_t at) {
        while (chain_of[at] != at) {
            chain_of[at] = chain_of[chain_of[at]];
            at = chain_of[at];
        }
        return at;
    };
    // A PROVIDER OF MORE SYSTEMS THAN THERE ARE SLICES JOINS NO CHAIN (register P1186, plan row 4.6, AC-AVT-ECS-0007).
    // ase-gis lays the free room once per round (GisSpcRoomCalcSystem) and 33 of its Dissemination systems run after
    // it; as a chain edge that one provider joined 64 unrelated calculations over places 0..245 of the module into one
    // chain, and the plan of run 1797805824 laid 9004 us into one slice. Such a provider is laid before its consumers
    // and read by each of them, it publishes nothing they hand back, so its edges keep their order through deps without
    // joining the consumers; every other edge still joins a calculation and its publish into one pass.
    Places fan_in(count, 0u);
    for (uint32_t i = 0u; i < count && i < deps.size(); ++i) {
        for (const uint32_t d : deps[i]) {
            if (d < count && units[d] == units[i]) {
                fan_in[d] += 1u;
            }
        }
    }
    for (uint32_t i = 0u; i < count && i < deps.size(); ++i) {
        for (const uint32_t d : deps[i]) {
            if (d >= count || units[d] != units[i] || fan_in[d] > DISSEMINATION_SLICES) {
                continue;
            }
            const uint32_t a = chain_root(i);
            const uint32_t b = chain_root(d);
            if (a != b) {
                chain_of[a < b ? b : a] = a < b ? a : b;
            }
        }
    }
    for (uint32_t i = 0u; i < count; ++i) {
        chain_of[i] = chain_root(i);
    }
    return chain_of;
}

ase::containers::Vector<uint32_t> lay_chains(
    const ase::containers::Vector<uint32_t>& order,
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& deps,
    const ase::containers::Vector<uint32_t>& units,
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& keys,
    const ase::containers::Vector<ase::containers::Vector<uint32_t>>& reads) {
    const Places chain_of = run_after_chains(deps, units);
    const size_t count = order.size();

    // what every place waits for: its run_after, and the writer before it of every hub key it writes
    PlaceRows followers(count);
    Places waits(count, 0u);
    Places outside(count, 0u);  // per chain: the waits of its systems on systems of other chains
    const auto wait_on = [&](uint32_t before, uint32_t after) {
        followers[before].push_back(after);
        waits[after] += 1u;
        if (chain_of[before] != chain_of[after]) {
            outside[chain_of[after]] += 1u;
        }
    };
    // A READER KEEPS ITS PLACE BETWEEN THE WRITERS OF ITS KEY (register B4402, AC-AVT-GIS-0188): the level plan reads
    // from this order which of two systems that meet on a key comes first, so a reader waits for the writer before it
    // and the next writer waits for every reader since; two readers of one key still move freely
    // A READ OF THE ENTITY STORAGE HOLDS NO PLACE (register B4402, AC-AVT-ECS-0029, plan row 4.6): a creator never
    // meets a reader of the entity storage (level_plan.cpp entity_meets: App::run_schedule lays free places before the
    // level, so the create recycles a laid place); held behind every reader since the creator before it, a chain whose
    // tail creates stayed open over every head between, and the slice plan laid them all into one slice. Two creators
    // keep their rank as two writers of one key.
    const auto entity_key = static_cast<uint32_t>(entt::hashed_string::value("<entity>"));
    ase::containers::HashMap<uint32_t, uint32_t> last_writer;
    ase::containers::HashMap<uint32_t, Places> readers_since;
    for (const uint32_t at : order) {
        for (const uint32_t before : deps[at]) {
            wait_on(before, at);
        }
        if (at < reads.size()) {
            for (const uint32_t key : reads[at]) {
                if (key == entity_key) {
                    continue;
                }
                const auto writer = last_writer.find(key);
                if (writer != last_writer.end() && writer->second != at) {
                    wait_on(writer->second, at);
                }
                readers_since[key].push_back(at);
            }
        }
        for (const uint32_t key : keys[at]) {
            const auto writer = last_writer.find(key);
            if (writer != last_writer.end() && writer->second != at) {
                wait_on(writer->second, at);
            }
            const auto seen = readers_since.find(key);
            if (seen != readers_since.end()) {
                for (const uint32_t reader : seen->second) {
                    if (reader != at) {
                        wait_on(reader, at);
                    }
                }
                seen->second.clear();
            }
            last_writer[key] = at;
        }
    }

    Places laid;
    laid.reserve(count);
    ase::containers::Vector<uint8_t> emitted(count, 0u);
    while (laid.size() < count) {
        // the chain begun last goes on; else the first chain that waits for nothing outside it; else the first ready
        size_t same = count;
        size_t whole = count;
        size_t ready = count;
        for (size_t k = 0u; k < count && same == count; ++k) {
            const uint32_t at = order[k];
            if (emitted[at] != 0u || waits[at] != 0u) {
                continue;
            }
            if (!laid.empty() && chain_of[at] == chain_of[laid.back()]) {
                same = k;
            }
            if (whole == count && outside[chain_of[at]] == 0u) {
                whole = k;
            }
            if (ready == count) {
                ready = k;
            }
        }
        const size_t pick = same != count ? same : (whole != count ? whole : ready);
        if (pick == count) {
            break;  // nothing is ready: order does not hold deps
        }
        const uint32_t at = order[pick];
        emitted[at] = 1u;
        laid.push_back(at);
        for (const uint32_t after : followers[at]) {
            waits[after] -= 1u;
            if (chain_of[after] != chain_of[at]) {
                outside[chain_of[after]] -= 1u;
            }
        }
    }
    return laid;
}

ase::containers::Vector<CycleError> sort_systems_by_dependencies(SystemRegistry& registry) {
    ase::containers::Vector<CycleError> errors;

    // THE SYSTEMS OF A CONVERTED UNIT (ARCH_ASE_SCHEDULE 6.1a rule 11, P1105 B2): their run_after edges order nothing,
    // in the level plan (level_plan.cpp build_level_plan), in the chain plan (app.cpp round->deps) and here, so the
    // boot order of such a system comes from its registration alone. Name hash as the generated rows carry it.
    ase::containers::HashMap<uint32_t, bool> converted;
    size_t row_count = 0u;
    const SystemAccessRow* rows = system_access_rows(row_count);
    for (size_t r = 0u; r < row_count; ++r) {
        if ((rows[r].flags & ACCESS_CONVERTED) != 0u) converted[rows[r].name] = true;
    }

    for (auto& [schedule, systems] : registry.all_systems()) {
        if (systems.size() <= 1) continue;

        // Build name → index mapping
        ase::containers::HashMap<std::string, size_t> name_to_idx;
        for (size_t i = 0; i < systems.size(); ++i) {
            if (systems[i]) {
                name_to_idx[systems[i]->name()] = i;
            }
        }

        // Find matching SystemInfo for each system
        ase::containers::HashMap<std::string, const SystemInfo*> info_map;
        for (const auto& info : registry.infos()) {
            if (info.schedule == schedule) {
                info_map[info.name] = &info;
            }
        }

        // Build adjacency list and in-degree
        ase::containers::Vector<ase::containers::Vector<size_t>> adj(systems.size());
        ase::containers::Vector<int> in_degree(systems.size(), 0);

        for (size_t i = 0; i < systems.size(); ++i) {
            if (!systems[i]) continue;

            auto it = info_map.find(systems[i]->name());
            if (it == info_map.end()) continue;

            const auto* info = it->second;
            if (converted.find(static_cast<uint32_t>(entt::hashed_string::value(systems[i]->name()))) !=
                converted.end()) {
                continue;  // a system of a converted unit waits on no run_after edge (rule 11, P1105 B2)
            }
            for (const auto& dep : info->run_after) {
                auto dep_it = name_to_idx.find(dep);
                if (dep_it != name_to_idx.end()) {
                    // dep must run before i, so edge from dep → i
                    adj[dep_it->second].push_back(i);
                    in_degree[i]++;
                }
            }
        }

        // Kahn's algorithm: store INDICES, not pointers!
        // This is the FIX: we don't move any pointers until we confirm no cycle.
        //
        // THE READY SYSTEM REGISTERED FIRST RUNS NEXT (register B3713). A FIFO of the ready systems
        // emitted the schedule level by level: every module's first step, then every module's second, so the
        // units of the Dissemination interleaved over the whole schedule and its slice plan (app.cpp,
        // lay_slice_plan) laid 7/0/0/0/0/0/0/923 of 930 systems into one slice. Taking the lowest registration
        // index among the ready systems keeps each module's chains together: the adapter draft run of 21:53 on
        // 2026-12-14 laid 100/101/23/265/51/0/217/173. That run was red, on the draft criterion
        // AC-AVT-ADP-GODOT-0015 (early abort at sample 2), which proves no order right or wrong. The red runs of
        // 22:03 and 22:11 stopped on the terrain's first load, which waited for a preload ring the scarce hub
        // share never granted (TerrainHubLoadPubSystem), with this order and with the FIFO alike. Every run_after still holds: a
        // system is ready only once every system it runs after is emitted. The scan has no capacity to
        // overflow; one schedule holds at most some hundred systems, and it runs once at boot.
        //
        // An order no run_after states belongs to no sorter (WRFL_ASE_SYSTEM_SCHEDULING, section 4: the order
        // inside one schedule stands only as explicit run_after edges). The FIFO ran every edge-free system
        // first, and modules leaned on that without an edge: BdiAgtAsstRegSystem ran before the edge-free
        // BdiSpcSynSystem under this scan, found room 0 in the first Ingestion pass and refused its vein
        // (AC-AVT-BDI-0113 and 0114 red in the bdi fast run of 22:35 on 2026-12-14). Such a pair gets its
        // run_after in its module (bdi_ingestion_module.hpp), never a special order here.
        ase::containers::Vector<uint8_t> emitted(systems.size(), 0u);
        ase::containers::Vector<size_t> sorted_indices;
        sorted_indices.reserve(systems.size());

        for (size_t step = 0; step < systems.size(); ++step) {
            size_t u = systems.size();
            for (size_t i = 0; i < systems.size(); ++i) {
                if (emitted[i] == 0u && in_degree[i] == 0) {
                    u = i;
                    break;
                }
            }
            if (u == systems.size()) break;  // only systems on a cycle are left
            emitted[u] = 1u;
            sorted_indices.push_back(u);

            for (size_t v : adj[u]) {
                --in_degree[v];
            }
        }

        // Check for cycle
        if (sorted_indices.size() != systems.size()) {
            // Cycle detected! Find participants (nodes with remaining in-degree)
            CycleError error;
            error.schedule = schedule;
            for (size_t i = 0; i < systems.size(); ++i) {
                if (in_degree[i] > 0 && systems[i]) {
                    error.cycle_participants.push_back(systems[i]->name());
                }
            }

            // value_id ist der Schedule-Name — der bleibt je Aufrufstelle stabil und ist damit
            // der Filterschluessel. Der Zyklusteilnehmer wechselt und gehoert deshalb in
            // `detail`, nicht in value_id: ein wechselnder Wert dort machte jede Zeile zu einem
            // eigenen Schluessel.
            log::error(log::ERR::CAT::SCHEDULE_ORDER, "DependencySorter",
                       schedule_name(schedule),
                       error.cycle_participants.empty() ? "unknown"
                                                        : error.cycle_participants[0].c_str());

            errors.push_back(std::move(error));
            // Keep original order: systems vector is UNCHANGED (no nulls!)
            continue;
        }

        // DISSEMINATION IS LAID CHAIN BEHIND CHAIN (register B4402, AC-AVT-ADP-GODOT-0013). Its slices hold whole
        // chains and never leave the order of the schedule (AC-AVT-ECS-0015), so chains that interleave fall into one
        // slice together: the scan above laid the chains of ase-gis in turns, and a pass once a second carried 17 to 25
        // ms of them (adapter run 1797869971). The scan still says the order; lay_chains only moves what no run_after
        // and no rank of two writers of one hub key holds in place.
        if (schedule == Schedule::Dissemination) {
            ase::containers::HashMap<uint32_t, const SystemAccessRow*> row_of;
            for (size_t r = 0u; r < row_count; ++r) {
                row_of[rows[r].name] = &rows[r];
            }
            PlaceRows deps(systems.size());
            PlaceRows keys(systems.size());
            PlaceRows reads(systems.size());
            // A SYSTEM THAT TICKS ALONE KEEPS ITS PLACE TO EVERY OTHER (ACCESS_EXCLUSIVE, or no generated row): it
            // writes this key, which every system reads. A hash shared by keys of two kinds only holds a pair in place.
            const auto alone_key = static_cast<uint32_t>(entt::hashed_string::value("ACCESS_EXCLUSIVE"));
            Places units(systems.size(), 0u);
            for (size_t i = 0u; i < systems.size(); ++i) {
                for (const size_t v : adj[i]) {
                    deps[v].push_back(static_cast<uint32_t>(i));
                }
                if (!systems[i]) continue;
                if (const auto info = info_map.find(systems[i]->name()); info != info_map.end()) {
                    units[i] = info->second->mod_hash;
                }
                const auto row = row_of.find(static_cast<uint32_t>(entt::hashed_string::value(systems[i]->name())));
                reads[i].push_back(alone_key);
                if (row == row_of.end() || (row->second->flags & ACCESS_EXCLUSIVE) != 0u) {
                    keys[i].push_back(alone_key);
                }
                if (row != row_of.end()) {
                    const SystemAccessRow& access = *row->second;
                    const uint32_t* pool = system_access_pool();
                    keys[i] = written_keys(access, pool);
                    if ((access.flags & ACCESS_EXCLUSIVE) != 0u) {
                        keys[i].push_back(alone_key);
                    }
                    for (const uint32_t key : row_keys(access, pool, access.reads, access.writes)) {
                        keys[i].push_back(key);
                    }
                    const uint32_t ctx_at = access.reads + access.writes;
                    for (const uint32_t key : row_keys(access, pool, ctx_at + access.ctx_reads, access.ctx_writes)) {
                        keys[i].push_back(key);
                    }
                    for (const uint32_t key : row_keys(access, pool, 0u, access.reads)) {
                        reads[i].push_back(key);
                    }
                    for (const uint32_t key : row_keys(access, pool, ctx_at, access.ctx_reads)) {
                        reads[i].push_back(key);
                    }
                    const uint32_t hub_at = ctx_at + access.ctx_reads + access.ctx_writes;
                    for (const uint32_t key : row_keys(access, pool, hub_at, access.hub_reads)) {
                        reads[i].push_back(key);
                    }
                }
            }
            Places order;
            order.reserve(sorted_indices.size());
            for (const size_t at : sorted_indices) {
                order.push_back(static_cast<uint32_t>(at));
            }
            sorted_indices.clear();
            for (const uint32_t at : lay_chains(order, deps, units, keys, reads)) {
                sorted_indices.push_back(at);
            }
        }

        // No cycle: apply the permutation to BOTH schedule_systems_ (tick loop)
        // AND schedule_info_indices_ (boot logger) atomically, so on_start order
        // matches tick order. Previously only schedule_systems_ was reordered,
        // which caused run_after to be silently ignored during boot.
        registry.reorder_schedule(schedule, sorted_indices);
    }

    return errors;
}

}  // namespace ase::ecs::internal
