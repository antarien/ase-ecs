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
 * @modified    2026-12-13
 * @version     00.01.17.00068 [feat]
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
// Core tag EcsDtyTag, declared in its own header.
#include <ase/ecs/components/tag/ecs_dty_tag.hpp>
// Layer 0: ase::math::abs carries the two float comparisons in the system case below. The
// engine reaches std:: arithmetic through ase-math and through nothing else, so a test spelling
// it directly would be teaching the form it exists to pin.
#include <ase/math/math.hpp>
// destroy_batch, the range destroy that touches only the pools that can hold the range
#include <ase/ecs/destroy.hpp>
// The logger slot of ase-log and the callback sink of its backend: the net case catches the lines of the scheduler
#include <ase/log/log.hpp>
#include <spdlog/sinks/callback_sink.h>
#include <spdlog/spdlog.h>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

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

// The Kinetic tier, its fixed step, its account and the slow tiers are judged by the acceptance criteria of
// core/ase-ecs/acceptance/ in test_ecs_acceptance.cpp (PLAN_ASE_TICK, T.1).

/** Holds the lines the log writes while it lives, through a callback sink in the logger slot of ase-log. */
class SchedulerLineProbe {
public:
    SchedulerLineProbe() : kept_(ase::log::internal::logger_slot()) {
        auto sink = std::make_shared<spdlog::sinks::callback_sink_mt>([this](const spdlog::details::log_msg& msg) {
            lines_.emplace_back(msg.payload.data(), msg.payload.size());
        });
        auto logger = std::make_shared<spdlog::logger>("ecs-scheduler-line-probe", sink);
        logger->set_level(spdlog::level::trace);
        ase::log::internal::logger_slot() = logger;
    }
    ~SchedulerLineProbe() { ase::log::internal::logger_slot() = kept_; }
    SchedulerLineProbe(const SchedulerLineProbe&) = delete;
    SchedulerLineProbe& operator=(const SchedulerLineProbe&) = delete;

    /** The lines that carry `text`. */
    int count(const std::string& text) const {
        int found = 0;
        for (const std::string& line : lines_) {
            found += line.find(text) != std::string::npos ? 1 : 0;
        }
        return found;
    }

private:
    std::shared_ptr<spdlog::logger> kept_;
    std::vector<std::string> lines_;
};

// The schedules and events of the scheduler run nothing here: the case reads only its account and its lines.
void run_nothing(void* /*user*/, Schedule /*schedule*/, float /*dt*/) {}
void drain_nothing(void* /*user*/) {}

/**
 * PLAN_ASE_TICK T.2 point 2 and AC-AVT-ECS-0005: the net is never met in operation. A tick brings at most
 * KINETIC_SPAN_MAX (4 s) onto an account that holds less than one step, and KINETIC_STEPS_MAX (120) steps of 1/30 s
 * carry 4 s, so even the longest tick leaves less than one step behind: the scheduler holds no step back and writes
 * neither the grip line naming kinetic_steps_max nor its release, over the longest tick and the ticks after it.
 */
TEST_CASE("test_tick_net_lines - the longest tick meets no net and writes no grip line") {
    SchedulerLineProbe probe;
    // RED when: the probe catches no line at all, so its zeros below would measure the probe, not the scheduler.
    ase::log::warn(ase::log::WRN::CAT::CAPACITY_REACHED, "TickScheduler", "net_line_probe", 1.0f, 1.0f);
    CHECK(probe.count("net_line_probe") == 1);
    internal::TickScheduler scheduler;
    const float step = 1.0f / 30.0f;
    scheduler.tick(step * 0.9f, run_nothing, drain_nothing, nullptr);  // a rest just under one step on the account
    scheduler.tick(4.0f, run_nothing, drain_nothing, nullptr);
    for (int tick = 0; tick < 30; ++tick) {
        scheduler.tick(step, run_nothing, drain_nothing, nullptr);
    }
    // RED when: the net held whole steps back, so a tick of KINETIC_SPAN_MAX lost its time to the next ticks.
    CHECK(scheduler.cap_hits() == 0u);
    // RED when: the scheduler wrote a grip or a release line of the net.
    CHECK(probe.count("kinetic_steps_max") == 0);
    CHECK(probe.count("net released") == 0);
}

}  // namespace ase::ecs
