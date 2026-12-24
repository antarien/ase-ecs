/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        test_ecs_chain_order.cpp
 * @design      DSGN_016
 * @brief       Pins that Dissemination is laid chain behind chain, every run_after and every writer rank held
 * @description The slices of Dissemination hold whole chains (systems of one unit joined by run_after) in the order
 *              of the schedule. Interleaved chains therefore fall into one slice together. The sorter lays them one
 *              behind the other (register B4402), and these cases pin what that order keeps:
 *
 *              1. The chains of one unit registered in turns come out one behind the other, the same on every run.
 *              2. Every run_after holds, also between two chains.
 *              3. A provider of more systems than there are slices joins no chain.
 *              4. Two writers of one hub key keep their order: the lane journal lands their writes by it.
 *              5. The sorter does it in Dissemination and leaves the order of every other schedule as registered.
 *              6. A chain runs in the same slice of every round, whatever its systems cost on this machine: the same
 *                 start state gives the same new state (ARCH_ASE_SCHEDULE 6.1a rule 0, register B4413).
 *              7. The access table carries the catalogued cost of a round, the weight the plan lays by.
 *              8. A creator of the entity storage keeps no place to a reader of it (level_plan.cpp entity_meets):
 *                 the creator closes its chain before the reader, where a reader of any other key holds it behind.
 *
 *              The counter probe stands in case 5: the same registration in Dynamics comes out in turns, which is
 *              what Dissemination gave before. Case 6 loads the first chain in one App and the last in the other: a
 *              plan by measured time lays the two apart.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/validation/check
 * @usecase     usecase:101323 - test a unit in isolation
 * @actor       Engine Unit Test (ENGUTEST)
 * @created     2026-12-21
 * @modified    2026-12-24
 * @version     00.01.15.00003 [feat]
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

#include <doctest/doctest.h>

#include <ase/ecs/app_lifecycle.hpp>
#include <ase/ecs/app_unit.hpp>
#include <ase/ecs/internal/dependency_sorter.hpp>
#include <ase/ecs/internal/system_access.hpp>
#include <ase/ecs/system_base.hpp>

#include <ase/containers/vector.hpp>
#include <ase/utils/clock.hpp>

#include <entt/core/hashed_string.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace ase::ecs {

namespace {

using Places = ase::containers::Vector<uint32_t>;
using PlaceRows = ase::containers::Vector<ase::containers::Vector<uint32_t>>;

/** Six systems that do nothing: the order they are laid in is what the cases read. */
class ChainFirstOneSystem : public System {
public:
    const char* name() const override { return "ChainFirstOneSystem"; }
    void tick(Registry& /*registry*/, float /*dt*/) override {}
};

class ChainFirstTwoSystem : public System {
public:
    const char* name() const override { return "ChainFirstTwoSystem"; }
    void tick(Registry& /*registry*/, float /*dt*/) override {}
};

class ChainNextOneSystem : public System {
public:
    const char* name() const override { return "ChainNextOneSystem"; }
    void tick(Registry& /*registry*/, float /*dt*/) override {}
};

class ChainNextTwoSystem : public System {
public:
    const char* name() const override { return "ChainNextTwoSystem"; }
    void tick(Registry& /*registry*/, float /*dt*/) override {}
};

/** Registers two chains of one unit in turns: first one, next one, first two, next two. */
void lay_turns(App& app, Schedule schedule) {
    app.set_source("ase-chain-unit");
    app.add_system<ChainFirstOneSystem>(schedule);
    app.add_system<ChainNextOneSystem>(schedule);
    app.add_system_with<ChainFirstTwoSystem>(schedule).run_after("ChainFirstOneSystem");
    app.add_system_with<ChainNextTwoSystem>(schedule).run_after("ChainNextOneSystem");
}

/** The names of a schedule in its order after the sort. */
std::string order_of(App& app, Schedule schedule) {
    std::string line;
    for (const auto& system : app.systems_for(schedule)) {
        line += std::string(line.empty() ? "" : " ") + system->name();
    }
    return line;
}

/** The places 0 to count - 1 as registered: an order that holds every run_after of the cases below. */
Places as_registered(uint32_t count) {
    Places order;
    for (uint32_t at = 0u; at < count; ++at) {
        order.push_back(at);
    }
    return order;
}

/** Where every place stands in an order. */
Places seats_of(const Places& order) {
    Places seats(order.size(), 0u);
    for (uint32_t at = 0u; at < order.size(); ++at) {
        seats[order[at]] = at;
    }
    return seats;
}

constexpr uint32_t ROUND_CHAINS = 4u;          // chains of one system each
constexpr uint32_t ROUND_PASSES = 32u;         // passes in one interval of the Cyclic tier
constexpr float ROUND_PASS_S = 1.0f / 32.0f;   // exact in binary: every round begins at the same pass of its interval
constexpr uint32_t ROUND_COUNT = 5u;           // the first round weighs nothing measured, the others could
constexpr int64_t ROUND_LOAD_NS = 2000000;     // the time the loaded chain burns, far over what the others take

/** What the four chains write: the pass each ran in, round by round. */
struct RoundTape {
    uint32_t loaded = 0u;      // the chain that burns ROUND_LOAD_NS
    uint32_t pass = 0u;        // the pass being ticked
    PlaceRows ran{ROUND_CHAINS};  // per chain the passes it ran in
};

/** A chain of one system: it notes its pass, and burns time where the tape loads it. */
template <uint32_t N>
class RoundChainSystem : public System {
public:
    const char* name() const override {
        constexpr const char* names[ROUND_CHAINS] = {"RoundChainZeroSystem", "RoundChainOneSystem",
                                                     "RoundChainTwoSystem", "RoundChainThreeSystem"};
        return names[N];
    }
    void tick(Registry& registry, float /*dt*/) override {
        auto& tape = registry.ctx().get<RoundTape>();
        tape.ran[N].push_back(tape.pass);
        if (tape.loaded != N) {
            return;
        }
        const int64_t begun = ase::utils::monotonic_nanos();
        while (ase::utils::monotonic_nanos() - begun < ROUND_LOAD_NS) {
        }
    }
};

/** The passes every chain ran in over ROUND_COUNT rounds of an embedded App whose chain `loaded` burns time. */
PlaceRows passes_ran(uint32_t loaded) {
    App app(APP_LIFE_HOST);
    auto& tape = app.registry().ctx().emplace<RoundTape>();
    tape.loaded = loaded;
    app.set_source("ase-round-unit");
    app.add_system<RoundChainSystem<0u>>(Schedule::Dissemination);
    app.add_system<RoundChainSystem<1u>>(Schedule::Dissemination);
    app.add_system<RoundChainSystem<2u>>(Schedule::Dissemination);
    app.add_system<RoundChainSystem<3u>>(Schedule::Dissemination);
    app.startup();
    for (tape.pass = 0u; tape.pass < ROUND_COUNT * ROUND_PASSES; ++tape.pass) {
        app.tick(ROUND_PASS_S);
    }
    PlaceRows ran = tape.ran;
    app.shutdown();
    return ran;
}

}  // namespace

TEST_CASE("interleaved chains of one unit are laid one behind the other, the same on every run") {
    // three chains of three systems in turns: 0-3-6, 1-4-7, 2-5-8
    const PlaceRows deps{{}, {}, {}, {0u}, {1u}, {2u}, {3u}, {4u}, {5u}};
    const Places units(9u, 7u);
    const PlaceRows keys(9u);

    const Places order = internal::lay_chains(as_registered(9u), deps, units, keys);
    CHECK(order == Places{0u, 3u, 6u, 1u, 4u, 7u, 2u, 5u, 8u});
    CHECK(internal::lay_chains(as_registered(9u), deps, units, keys) == order);
    // laid a second time over its own result it stands
    CHECK(internal::lay_chains(order, deps, units, keys) == order);
}

TEST_CASE("a chain begins only once everything it runs after outside itself stands") {
    // chain 0-3 of unit 7 waits at place 3 for place 2 of unit 8, which closes the chain 1-2
    const PlaceRows deps{{}, {}, {1u}, {0u, 2u}};
    const Places units{7u, 8u, 8u, 7u};
    const PlaceRows keys(4u);

    const Places order = internal::lay_chains(as_registered(4u), deps, units, keys);
    CHECK(order == Places{1u, 2u, 0u, 3u});
}

TEST_CASE("a provider of more systems than there are slices joins no chain") {
    PlaceRows deps(1u);
    for (uint32_t at = 0u; at <= internal::DISSEMINATION_SLICES; ++at) {
        deps.push_back({0u});
    }
    const Places units(deps.size(), 7u);
    const Places chains = internal::run_after_chains(deps, units);
    for (uint32_t at = 0u; at < chains.size(); ++at) {
        CHECK(chains[at] == at);
    }
    // one consumer fewer and the provider joins them all
    deps.pop_back();
    const Places fewer(deps.size(), 7u);
    for (const uint32_t chain : internal::run_after_chains(deps, fewer)) {
        CHECK(chain == 0u);
    }
}

TEST_CASE("two writers of one hub key keep their order") {
    // two chains in turns, 0-2 and 1-3; the systems 1 and 2 write one key, so 1 stays before 2
    const PlaceRows deps{{}, {}, {0u}, {1u}};
    const Places units(4u, 7u);
    PlaceRows keys(4u);

    // without the key the chains part, and 2 runs before 1
    const Places parted = seats_of(internal::lay_chains(as_registered(4u), deps, units, keys));
    CHECK(parted[2] < parted[1]);

    keys[1] = {42u};
    keys[2] = {42u};
    const Places order = internal::lay_chains(as_registered(4u), deps, units, keys);
    CHECK(order.size() == 4u);
    const Places seats = seats_of(order);
    CHECK(seats[1] < seats[2]);
    CHECK(seats[0] < seats[2]);
    CHECK(seats[1] < seats[3]);
}

TEST_CASE("a creator of the entity storage keeps no place to a reader of it") {
    // chain 0-2 of unit 7, its tail 2 creates entities; place 1 of unit 8 reads the entity storage between them
    const PlaceRows deps{{}, {}, {0u}};
    const Places units{7u, 8u, 7u};
    const auto entity = static_cast<uint32_t>(entt::hashed_string::value("<entity>"));
    PlaceRows keys(3u);
    PlaceRows reads(3u);
    keys[2] = {entity};
    reads[1] = {entity};
    // the creator closes its chain before the reader: creates are journal entries and never meet a reader
    CHECK(internal::lay_chains(as_registered(3u), deps, units, keys, reads) == Places{0u, 2u, 1u});

    // counter probe: a reader of any other key holds the next writer behind it, and the chain stays open over it
    keys[2] = {42u};
    reads[1] = {42u};
    CHECK(internal::lay_chains(as_registered(3u), deps, units, keys, reads) == Places{1u, 0u, 2u});
}

TEST_CASE("the sorter lays Dissemination chain behind chain and every other schedule as registered") {
    App app;
    lay_turns(app, Schedule::Dissemination);
    CHECK(internal::sort_systems_by_dependencies(app.system_registry()).empty());
    CHECK(order_of(app, Schedule::Dissemination) ==
          "ChainFirstOneSystem ChainFirstTwoSystem ChainNextOneSystem ChainNextTwoSystem");

    // sorted a second time (a late registration) the order stands
    CHECK(internal::sort_systems_by_dependencies(app.system_registry()).empty());
    CHECK(order_of(app, Schedule::Dissemination) ==
          "ChainFirstOneSystem ChainFirstTwoSystem ChainNextOneSystem ChainNextTwoSystem");

    // the counter probe: the ready system registered first runs next, the order Dissemination had before
    App turns;
    lay_turns(turns, Schedule::Dynamics);
    CHECK(internal::sort_systems_by_dependencies(turns.system_registry()).empty());
    CHECK(order_of(turns, Schedule::Dynamics) ==
          "ChainFirstOneSystem ChainNextOneSystem ChainFirstTwoSystem ChainNextTwoSystem");
}

TEST_CASE("a chain runs in the same slice of every round, whatever its systems cost") {
    const PlaceRows first_loaded = passes_ran(0u);
    const PlaceRows last_loaded = passes_ran(ROUND_CHAINS - 1u);
    for (uint32_t chain = 0u; chain < ROUND_CHAINS; ++chain) {
        CAPTURE(chain);
        // two sets of measured costs, one plan
        CHECK(first_loaded[chain] == last_loaded[chain]);
        REQUIRE(first_loaded[chain].size() >= ROUND_COUNT - 1u);
        // and the same slice in every round: the pass inside its interval never moves
        for (const uint32_t pass : first_loaded[chain]) {
            CHECK(pass % ROUND_PASSES == first_loaded[chain][0] % ROUND_PASSES);
        }
    }
    // the round is sliced: its first and its last chain run in different passes
    CHECK(first_loaded[0][0] < first_loaded[ROUND_CHAINS - 1u][0]);
}

TEST_CASE("the access table carries the catalogued cost of a round") {
    size_t count = 0u;
    const internal::SystemAccessRow* rows = internal::system_access_rows(count);
    uint32_t weighed = 0u;
    for (size_t at = 0u; at < count; ++at) {
        weighed += rows[at].round_us > 1u ? 1u : 0u;
    }
    CHECK(weighed > 0u);
}

}  // namespace ase::ecs
