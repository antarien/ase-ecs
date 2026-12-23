cmake_minimum_required(VERSION 3.20)

#[[
WHY THIS FILE EXISTS AT ALL - measured 2026-09-01:

core/ase-ecs was the only core module whose test target was declared INLINE in the module
CMakeLists (core/ase-ecs/CMakeLists.txt:193-196). All seven siblings - codegen, console,
convert, markdown, neo4j, serial, vault - carry their own tests/CMakeLists.txt. The inline form
is what kept the target without a doctest dependency: there was no place that pulled one in,
and tests/test_ecs.cpp said so in its own header and reported it as an open item instead of
closing it. This file closes it.

The doctest lookup is the self-contained form of the core siblings (codegen, console, convert,
markdown all do exactly this): find_package first, FetchContent as the fallback. It is a no-op
when a parent scope has already made doctest available, so a tier build pays for it once.

Copyright (c) Jan Ohlmann. All rights reserved.
Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
SPDX-License-Identifier: LicenseRef-ASE-LIC
]]
find_package(doctest QUIET)
if(NOT doctest_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG v2.4.12
    )
    FetchContent_MakeAvailable(doctest)
endif()

add_executable(ase-ecs-test
    test_ecs.cpp
)

#[[
The doctest entry point is switched on here rather than through a define in the test source, so
the test file stays free of macro definitions. Wording and form are taken from the two
foundation reference targets that already carry it: foundation/ase-math/tests/CMakeLists.txt
and foundation/ase-types/tests/CMakeLists.txt.

THE ONE THING TO CHECK BEFORE COPYING THIS BLOCK ELSEWHERE: target_compile_definitions hands
the macro to EVERY translation unit of the target. With more than one source that means more
than one main(), and it breaks at LINK time - after a green content gate. This target has
exactly one source, so the target-wide form is the equivalent one here. A multi-source target
needs set_source_files_properties on the single source instead.
]]
target_compile_definitions(ase-ecs-test
    PRIVATE
        DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
)

target_compile_features(ase-ecs-test PRIVATE cxx_std_20)

target_link_libraries(ase-ecs-test
    PRIVATE
        ase::ecs
        #[[
        Layer 0, for ase::math::abs in the two float comparisons of the system tick case.
        ase-ecs itself does not link ase::math - the test does, and only the test.
        ]]
        ase::math
        doctest::doctest
)

add_test(NAME ase-ecs-test COMMAND ase-ecs-test)

set_target_properties(ase-ecs-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

#[[
THE HOST-OWNED LIFECYCLE OF App (APP_LIFE_HOST, PLAN_ASE_VIVARIUM_PHASE_00_CONTRACT section 00.1)
gets its OWN target and does not become a second source of ase-ecs-test. The reason is the
warning above: DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN is switched on target-wide, so a second source
in that target would bring a second main() and break at link time. One source per target keeps
the target-wide form equivalent here as well.

It needs nothing beyond ase::ecs: the signal-mask probe uses pthread_sigmask, which ase-ecs
itself calls, and the log-sink probe uses ase::log, which ase::ecs links publicly.
]]
add_executable(ase-ecs-host-test
    test_ecs_host_lifecycle.cpp
)

target_compile_definitions(ase-ecs-host-test
    PRIVATE
        DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
)

target_compile_features(ase-ecs-host-test PRIVATE cxx_std_20)

target_link_libraries(ase-ecs-host-test
    PRIVATE
        ase::ecs
        doctest::doctest
)

add_test(NAME ase-ecs-host-test COMMAND ase-ecs-host-test)

set_target_properties(ase-ecs-host-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

#[[
THE FIVE PART HEADERS OF App (app_assembly, app_lifecycle, app_plane, app_system_builder, app_unit)
get a target of their own as well, case usecase:100357 - run the tick loop. Its one source includes
the parts and never app.hpp: app.hpp still carries the same definitions until it becomes their
collector, so a unit that included both would see every name twice. This target is the unit that
compiles the parts on their own and shows that the App they carry assembles a module, ticks its
system and holds it by its plane.
]]
add_executable(ase-ecs-app-parts-test
    test_ecs_app_parts.cpp
)

target_compile_definitions(ase-ecs-app-parts-test
    PRIVATE
        DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
)

target_compile_features(ase-ecs-app-parts-test PRIVATE cxx_std_20)

target_link_libraries(ase-ecs-app-parts-test
    PRIVATE
        ase::ecs
        doctest::doctest
)

add_test(NAME ase-ecs-app-parts-test COMMAND ase-ecs-app-parts-test)

set_target_properties(ase-ecs-app-parts-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

#[[
THE ORDER OF DISSEMINATION (register B4402, usecase:101323 - test a unit in isolation) gets its own target for the
same reason as the two above: one source per target, so the target-wide main switch stays equivalent. It pins that
the sorter lays the chains of the schedule one behind the other, holds every run_after and the rank of two writers of
one hub key, and leaves every other schedule as registered.
]]
add_executable(ase-ecs-chain-order-test
    test_ecs_chain_order.cpp
)

target_compile_definitions(ase-ecs-chain-order-test
    PRIVATE
        DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
)

target_compile_features(ase-ecs-chain-order-test PRIVATE cxx_std_20)

target_link_libraries(ase-ecs-chain-order-test
    PRIVATE
        ase::ecs
        doctest::doctest
)

add_test(NAME ase-ecs-chain-order-test COMMAND ase-ecs-chain-order-test)

set_target_properties(ase-ecs-chain-order-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

#[[
THE ACCEPTANCE PROGRAM OF THE TICK SCHEDULER (PLAN_ASE_TICK, T.1; usecase:100357 - run the
tick loop). ase-ecs-acceptance-test reads every criterion of core/ase-ecs/acceptance/, drives the real
internal::TickScheduler through the scenario it names, judges the trace, runs its counter probe and the
RapidCheck draws, and writes core/ase-ecs/acceptance/verdict/verdict.json for the gate. It replaces the three
Kinetic cases of test_ecs.cpp (catch-up, pass span, substeps), which judged the variable rest step as correct.
One source, so the target-wide DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN holds one main(). The folder and the build
reach the program as compile definitions, the form of ase-physics-acceptance-test.
]]
add_executable(ase-ecs-acceptance-test
    test_ecs_acceptance.cpp
)

target_compile_definitions(ase-ecs-acceptance-test
    PRIVATE
        DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
        ASE_ECS_ACCEPTANCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../acceptance"
        ASE_ACCEPTANCE_BUILD="${CMAKE_BINARY_DIR}"   # the build the verdict came from (acceptance_verdict.hpp)
)

target_compile_features(ase-ecs-acceptance-test PRIVATE cxx_std_20)

target_link_libraries(ase-ecs-acceptance-test
    PRIVATE
        ase::ecs
        ase::tests-acceptance   # the criterion loader, the measures, RapidCheck
        doctest::doctest
)

# THE UNIT HOOK RUNS THIS PROGRAM, NEVER CTEST (operator 2026-12-06: acceptance criteria run through the hooks
# at the write and are no step of the app build). tools/ase-forge/ase-harness/lib/unit_acceptance.py builds this
# target alone after a write into its unit or its closure, runs it within ASE_ACCEPTANCE_DEADLINE_S and keeps the
# run record of its verdict (ARCH_ASE_AUT, section Der Hook-Lauf).
set_target_properties(ase-ecs-acceptance-test PROPERTIES EXCLUDE_FROM_ALL ON ASE_ACCEPTANCE_DEADLINE_S 300)

set_target_properties(ase-ecs-acceptance-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
