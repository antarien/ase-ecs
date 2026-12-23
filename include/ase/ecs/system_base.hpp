#pragma once

/**
 * ASE CORE INFRASTRUCTURE HEADER
 *
 * @file        system_base.hpp
 * @brief       The System base class every ECS system derives from and the tick loop runs
 * @description Declares the base class the tick loop runs: name, tick, on_start, on_stop, the boot phase and the
 *              enabled switch. It is written in the entity handle and the Registry and includes those two
 *              sub-headers alone, never the collector entity.hpp: the id helpers and the storage and view aliases
 *              reach only their own readers.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    structure/datatype
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-20
 * @modified    2026-12-20
 * @version     00.00.00.00001 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * WHY A FILE OF ITS OWN (header ratchet, WRFL_ASE_TIER_WIPE step 2): system.hpp is read by 4542 own units of the app
 * build and ends as the collector of its purposes. Through the collector entity.hpp it carried entity_id_util.hpp and
 * view_alias.hpp into 4659 of 5248 units while no system named them (validate_used_type_includes, 2026-12-20). The
 * base class is the one purpose every system reads; it names Registry and Entity and nothing of the id helpers or
 * the aliases. It defines no constant, so it is no types.hpp (entity.hpp records why that name would make it the
 * SSOT of constants), and it exports no symbol and defines no macro, so neither rule conflict plugin_interface.hpp
 * carries on purpose stands here. It is no part of the World facade either (world.hpp runs nothing).
 *
 * WHAT THIS HEADER GIVES AND WHAT IT DOES NOT
 *
 * The World facade lives in ase/ecs/world.hpp and the containers in ase/containers/. This header does not include
 * them: a file that names World or Vector includes their header itself. Whoever names entity_id or entity_version
 * includes ase/ecs/entity_id_util.hpp, whoever names Storage or View1..View4 includes ase/ecs/view_alias.hpp.
 * Build order between systems is stated where they are registered, with SystemBuilder::run_after in app.hpp, never
 * inside the system.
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
#include <ase/ecs/registry.hpp>

namespace ase::ecs {

/**
 * Base class for ECS systems
 *
 * Systems contain logic that operates on entities with specific components.
 * Override tick() to implement system behavior.
 *
 * Systems are registered via the App builder:
 *   app.add_system<MySystem>(Schedule::Dynamics);
 */
class System {
public:
    virtual ~System() = default;

    /// System name for debugging/profiling
    [[nodiscard]] virtual const char* name() const = 0;

    /// Called every frame/tick
    virtual void tick(Registry& registry, float dt) = 0;

    /// Called on system startup
    virtual void on_start(Registry& /*registry*/) {}

    /// Called on system shutdown
    virtual void on_stop(Registry& /*registry*/) {}

    /// System phase (for boot order) - set by SystemRegistry
    [[nodiscard]] int phase() const { return phase_; }
    void set_phase(int phase) { phase_ = phase; }

    /// System priority within phase (lower = runs first)
    [[nodiscard]] virtual int priority() const { return 0; }

    /// Is system enabled?
    [[nodiscard]] bool enabled() const { return enabled_; }
    void set_enabled(bool enabled) { enabled_ = enabled; }

private:
    bool enabled_ = true;
    int phase_ = 0;
};

}  // namespace ase::ecs
