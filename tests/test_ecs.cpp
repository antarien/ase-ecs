/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        test_ecs.cpp
 * @brief       Pins entity lifetime, component storage, views, tags and system execution of ase-ecs
 * @description ASE ECS Module Tests
 *
 *              WHY THIS FILE USES CHECK AND NOT assert(): the server builds compile their test
 *              translation units with -O3 -DNDEBUG. Under NDEBUG assert() expands to nothing, so
 *              an assert-based check is an empty statement in the built configuration and a run
 *              reports success while checking nothing.
 *
 *              doctest carries the checks. The test target has its own tests/CMakeLists.txt, and
 *              that is what pulls doctest in. CHECK survives NDEBUG, names the failing EXPRESSION
 *              and BOTH VALUES rather than only the line, counts cases and assertions separately,
 *              and the run's exit status is the number of failed assertions. An entry point
 *              written by hand would bring back exactly the class doctest removes: a main() that
 *              returns 0 whether or not anything was checked.
 *
 *              ALMOST NOTHING HERE IS DECIDABLE AT COMPILE TIME, unlike the component tests in
 *              other modules: Position and Velocity are local test structs with NO default
 *              member initialisers (`float x, y, z;`), so there is no zero-initialisation to
 *              state. Only the Tag is - see the single static_assert below. Forcing more would
 *              mean inventing properties this file does not test.
 *
 *              A CHECK THAT TURNS RED IS A FINDING, NOT A REGRESSION. Do not "fix" it by
 *              weakening the check.
 *
 * META
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/validation/check
 * @design      DSGN_016
 * @usecase     usecase:101396 - assure engine component quality
 * @actor       Engine Unit Test (ENGUTEST)
 * @created     2026-08-20
 * @modified    2026-12-01
 * @version     00.01.17.00067 [feat]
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

#include <ase/ecs/system.hpp>
// App is where systems are registered and run - here as in the module and plugin files.
#include <ase/ecs/app.hpp>
#include <ase/ecs/internal/tick_scheduler.hpp>
#include <chrono>
// Core tag EcsDtyTag, declared in its own header.
#include <ase/ecs/components/tag/ecs_dty_tag.hpp>
// Layer 0: ase::math::abs carries the two float comparisons in the system case below. The
// engine reaches std:: arithmetic through ase-math and through nothing else, so a test spelling
// it directly would be teaching the form it exists to pin.
#include <ase/math/math.hpp>
// destroy_batch, the range destroy that touches only the pools that can hold the range
#include <ase/ecs/destroy.hpp>
#include <type_traits>

/**
 * THE CASES LIVE IN THE NAMESPACE OF WHAT THEY TEST, rather than next to it behind a global
 * `using namespace ase::ecs`. Such a using pulls EVERY name of the module into the scope that
 * also holds doctest and the standard library; a future name collision then hits a file that
 * has nothing to do with the matter.
 *
 * The second reason is the more important one here, and it concerns the base class below:
 * `ecs::System` resolves INSIDE ase::ecs because the lookup for `ecs` reaches the enclosing
 * namespace ase and finds ase::ecs there. The inheritance therefore stands under its full name
 * - which is the form a reader, and the rule that permits this one inheritance and no other,
 * recognises. Under a global `using namespace ase::ecs` it would read `System`.
 */
namespace ase::ecs {

// Test fixtures

struct Position {
    float x, y, z;
};

struct Velocity {
    float x, y, z;
};

struct Name {
    std::string value;
};

// A Tag carries no data - the one property of this file decidable while building. The type itself
// comes from the include at the top of this file, NOT from a local struct: it is the real core tag
// ase::ecs::EcsDtyTag, so this assertion states something about production code rather than about a
// test-local struct of the same name that could drift away from it.
static_assert(std::is_empty_v<EcsDtyTag>);

// Test system. It carries no member variable: a System is stateless, and the position the cases
// below read already proves how often it ticked.
class MovementSystem : public ecs::System {
public:
    const char* name() const override { return "MovementSystem"; }

    void tick(Registry& registry, float dt) override {
        auto view = registry.view<Position, Velocity>();
        for (auto [entity, pos, vel] : view.each()) {
            pos.x += vel.x * dt;
            pos.y += vel.y * dt;
            pos.z += vel.z * dt;
        }
    }
};

// Test cases
//
// EACH NAME CARRIES THE IDENTIFIER THE CASE IS SEARCHED BY - test_components and the others - so
// a search for that identifier lands here.

TEST_CASE("test_entity_creation - create, compare and destroy entities") {
    World world;

    auto e1 = world.create();
    auto e2 = world.create();

    CHECK(world.valid(e1));
    CHECK(world.valid(e2));
    CHECK(e1 != e2);

    world.destroy(e1);
    CHECK(!world.valid(e1));
    CHECK(world.valid(e2));
}

TEST_CASE("test_components - emplace, has, get, try_get and remove") {
    World world;

    auto entity = world.create();

    // Add components
    world.emplace<Position>(entity, 1.0f, 2.0f, 3.0f);
    world.emplace<Name>(entity, "Player1");

    // Check has
    CHECK(world.has<Position>(entity));
    CHECK(world.has<Name>(entity));
    CHECK(!world.has<Velocity>(entity));

    // Get components
    auto& pos = world.get<Position>(entity);
    CHECK(pos.x == 1.0f);
    CHECK(pos.y == 2.0f);
    CHECK(pos.z == 3.0f);

    auto& name = world.get<Name>(entity);
    CHECK(name.value == "Player1");

    // Try get
    auto* vel = world.try_get<Velocity>(entity);
    CHECK(vel == nullptr);

    // Remove component
    world.remove<Name>(entity);
    CHECK(!world.has<Name>(entity));
}

TEST_CASE("test_views - a view sees exactly the entities carrying its component set") {
    World world;

    // Create entities with different components
    auto e1 = world.create();
    world.emplace<Position>(e1, 0.0f, 0.0f, 0.0f);
    world.emplace<Velocity>(e1, 1.0f, 0.0f, 0.0f);

    auto e2 = world.create();
    world.emplace<Position>(e2, 10.0f, 0.0f, 0.0f);
    world.emplace<Velocity>(e2, 0.0f, 1.0f, 0.0f);

    auto e3 = world.create();
    world.emplace<Position>(e3, 20.0f, 0.0f, 0.0f);
    // No velocity

    // View with Position and Velocity. The lambda parameters stay UNNAMED rather than being
    // cast to (void): the loop counts rows, it does not read them.
    int count = 0;
    world.view<Position, Velocity>().each([&](auto, auto&, auto&) {
        ++count;
    });
    CHECK(count == 2);

    // View with just Position
    count = 0;
    world.view<Position>().each([&](auto, auto&) {
        ++count;
    });
    CHECK(count == 3);
}

TEST_CASE("test_systems - a registered system ticks over its schedule and moves the position") {
    // Systems are registered on App under a Schedule, the form production uses everywhere -
    // Dynamics is the movement tier (30 Hz, fixed step).
    App app;
    app.add_system<MovementSystem>(Schedule::Dynamics);

    // Create entity
    Registry& registry = app.registry();
    auto entity = registry.create();
    registry.emplace<Position>(entity, 0.0f, 0.0f, 0.0f);
    registry.emplace<Velocity>(entity, 10.0f, 0.0f, 0.0f);

    // Run the one schedule the system sits in
    app.run_schedule(Schedule::Dynamics, 0.1f);

    // Check position changed. The tolerance stays ABSOLUTE: doctest::Approx would compare
    // RELATIVELY, and at the second sample (2.0f) that silently doubles the window this test
    // was written with.
    auto& pos = registry.get<Position>(entity);
    CHECK(ase::math::abs(pos.x - 1.0f) < 0.001f);

    // Run again
    app.run_schedule(Schedule::Dynamics, 0.1f);
    CHECK(ase::math::abs(pos.x - 2.0f) < 0.001f);
}

TEST_CASE("test_tags - a tag-filtered view sees only tagged entities, before and after removal") {
    World world;

    auto e1 = world.create();
    world.emplace<Position>(e1, 0.0f, 0.0f, 0.0f);
    world.emplace<EcsDtyTag>(e1);  // Tag

    auto e2 = world.create();
    world.emplace<Position>(e2, 1.0f, 0.0f, 0.0f);
    // Not dirty

    // Count dirty entities
    int dirty_count = 0;
    world.view<Position, EcsDtyTag>().each([&](auto, auto&) {
        ++dirty_count;
    });
    CHECK(dirty_count == 1);

    // Remove dirty tag
    world.remove<EcsDtyTag>(e1);
    dirty_count = 0;
    world.view<Position, EcsDtyTag>().each([&](auto, auto&) {
        ++dirty_count;
    });
    CHECK(dirty_count == 0);
}

// Counts the destroy signal of the entity storage, the signal the hub managers listen on.
struct DropCount {
    int dropped = 0;
    void on_drop(Registry&, Entity) { ++dropped; }
};

TEST_CASE("test_destroy_batch - the range goes from every pool, small or large, and the rest stays") {
    Registry reg;
    DropCount drops;
    reg.on_destroy<Entity>().connect<&DropCount::on_drop>(drops);

    // Five entities to retire, every one with Position (a pool larger than the range); one also with Name
    // and one with Velocity (pools smaller than the range); EcsDtyTag stays empty.
    Entity doomed[5];
    Entity kept[6];
    for (Entity& entity : kept) {
        entity = reg.create();
        reg.emplace<Position>(entity, 1.0f, 2.0f, 3.0f);
    }
    for (Entity& entity : doomed) {
        entity = reg.create();
        reg.emplace<Position>(entity, 0.0f, 0.0f, 0.0f);
    }
    reg.emplace<Name>(doomed[2], std::string{"gone"});
    reg.emplace<Name>(kept[1], std::string{"stays"});
    reg.emplace<Velocity>(doomed[4], 1.0f, 0.0f, 0.0f);
    reg.emplace<Velocity>(kept[3], 0.0f, 1.0f, 0.0f);
    reg.storage<EcsDtyTag>();

    destroy_batch(reg, doomed, doomed + 5);

    // RED when: an entity of the range stays alive, or the entity storage is not erased last.
    for (Entity entity : doomed) {
        CHECK(!reg.valid(entity));
    }
    CHECK(drops.dropped == 5);
    // RED when: the large pool keeps a retired entity (remove over the range skipped).
    CHECK(reg.storage<Position>().size() == 6u);
    // RED when: a small pool is walked wrong - it keeps the retired entity or loses the one that stays.
    CHECK(reg.storage<Name>().size() == 1u);
    CHECK(reg.get<Name>(kept[1]).value == "stays");
    CHECK(reg.storage<Velocity>().size() == 1u);
    CHECK(reg.all_of<Velocity>(kept[3]));
    for (Entity entity : kept) {
        CHECK(reg.valid(entity));
        CHECK(reg.get<Position>(entity).y == 2.0f);
    }
    CHECK(reg.storage<EcsDtyTag>().empty());
}

/** What the tick scheduler handed the Dynamics schedule: the seconds it covered and how often it ran. */
struct KineticTally {
    float dynamics_s = 0.0f;
    uint32_t dynamics_runs = 0u;
};

void kinetic_tally_run(void* user, Schedule schedule, float dt) {
    if (schedule != Schedule::Dynamics) {
        return;
    }
    auto* tally = static_cast<KineticTally*>(user);
    tally->dynamics_s += dt;
    tally->dynamics_runs += 1u;
}

void kinetic_tally_drain(void* user) {
    (void)user;
}

TEST_CASE("test_kinetic_catchup - a frame longer than the step moves the Kinetic tier by the whole frame (P0773)") {
    // RED-WHEN: TickScheduler::tick runs one Kinetic step of min(dt, 1/30 s) per tick, or keeps part of the frame on
    // an account; Dynamics then covers less than the 0.25 s frame, and the first two CHECKs fail.
    internal::TickScheduler scheduler;
    KineticTally tally;
    // 0.25 s is max_frame_time_: five substeps of 0.05 s cover it whole, nothing stays on an account
    scheduler.tick(0.25f, kinetic_tally_run, kinetic_tally_drain, &tally);
    CHECK(tally.dynamics_runs == 5u);
    CHECK(ase::math::abs(tally.dynamics_s - 0.25f) < 0.0001f);
    // a frame shorter than a substep runs exactly one step of its own length
    scheduler.tick(0.01f, kinetic_tally_run, kinetic_tally_drain, &tally);
    CHECK(tally.dynamics_runs == 6u);
    CHECK(ase::math::abs(tally.dynamics_s - 0.26f) < 0.0001f);
}

/** What a measured pass handed the Kinetic and the Frame tier, and how long each Dynamics run holds the wall. */
struct PassTally {
    float dynamics_s = 0.0f;
    float reception_s = 0.0f;
    int64_t dynamics_wall_ns = 0;
};

void pass_tally_run(void* user, Schedule schedule, float dt) {
    auto* tally = static_cast<PassTally*>(user);
    if (schedule == Schedule::Reception) {
        tally->reception_s += dt;
    }
    if (schedule != Schedule::Dynamics) {
        return;
    }
    tally->dynamics_s += dt;
    // the test target links no ase-utils; the wall is held with the steady clock the scheduler's own clock reads
    const auto began = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count() <
           tally->dynamics_wall_ns) {
    }
}

TEST_CASE("test_kinetic_pass_span - a pass of the length measured on VM100 moves the Kinetic tier by its real span (B1347)") {
    // RED-WHEN: TickScheduler::tick moves the Kinetic tier by the frame clamped to max_frame_time_ (0.25 s), or drops
    // the account the wall budget left: a pass of 3.19 s then walks the figure 0.25 s, and the first CHECK fails.
    internal::TickScheduler scheduler;
    PassTally tally;
    scheduler.tick(3.19f, pass_tally_run, kinetic_tally_drain, &tally);
    // the eighth substep takes the whole rest of the span: the pass moves the tier by all of it
    CHECK(ase::math::abs(tally.dynamics_s - 3.19f) < 0.0001f);
    // the Frame tier keeps the frame ceiling: only the bodies follow the real span
    CHECK(ase::math::abs(tally.reception_s - scheduler.max_frame_time()) < 0.0001f);

    // RED-WHEN: the rest beyond the wall budget is dropped - each Dynamics run holds the wall for 200 ms, the budget
    // of a 0.78 s pass (0.39 s) ends after two runs, and the third substep must carry the rest of the span.
    PassTally slow;
    slow.dynamics_wall_ns = 200000000;
    scheduler.reset();
    scheduler.tick(0.78f, pass_tally_run, kinetic_tally_drain, &slow);
    CHECK(ase::math::abs(slow.dynamics_s - 0.78f) < 0.001f);
}

/** The substeps the tick scheduler handed the Dynamics schedule: how many, the longest and the last. */
struct SubstepTally {
    uint32_t runs = 0u;
    float longest_s = 0.0f;
    float last_s = 0.0f;
};

void substep_tally_run(void* user, Schedule schedule, float dt) {
    if (schedule != Schedule::Dynamics) {
        return;
    }
    auto* tally = static_cast<SubstepTally*>(user);
    tally->runs += 1u;
    tally->longest_s = ase::math::max(tally->longest_s, dt);
    tally->last_s = dt;
}

TEST_CASE("test_kinetic_substeps - a frame runs in substeps of at most 0.05 s, at most eight, the last takes the rest (B1378)") {
    // RED-WHEN: TickScheduler::tick runs the Kinetic tier in steps of the interval 1/30 s, in one step of the whole
    // frame, or in more than eight substeps: the walking figure then moves by another pace at another frame rate.
    internal::TickScheduler scheduler;
    // a frame of 0.12 s: 0.05, 0.05 and the rest 0.02
    SubstepTally cut;
    scheduler.tick(0.12f, substep_tally_run, kinetic_tally_drain, &cut);
    CHECK(cut.runs == 3u);
    CHECK(ase::math::abs(cut.longest_s - 0.05f) < 0.0001f);
    CHECK(ase::math::abs(cut.last_s - 0.02f) < 0.0001f);
    // a frame of 1/120 s: one substep of its own length
    SubstepTally fast;
    scheduler.tick(1.0f / 120.0f, substep_tally_run, kinetic_tally_drain, &fast);
    CHECK(fast.runs == 1u);
    CHECK(ase::math::abs(fast.last_s - 1.0f / 120.0f) < 0.00001f);
    // a frame of 1 s: seven substeps of 0.05 s and the eighth with the rest of 0.65 s
    SubstepTally long_frame;
    scheduler.tick(1.0f, substep_tally_run, kinetic_tally_drain, &long_frame);
    CHECK(long_frame.runs == 8u);
    CHECK(ase::math::abs(long_frame.last_s - 0.65f) < 0.0001f);
}

}  // namespace ase::ecs
