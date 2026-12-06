#pragma once

/**
 * ASE ECS COMPONENT
 *
 * @file        ecs_app_sta_net_comp.hpp
 * @brief       Net of the Kinetic account after the last tick (singleton)
 * @description Carries the two counters the tick scheduler keeps for the net of the Kinetic account: the ticks in
 *              which KINETIC_STEPS_MAX held whole steps back and the real seconds beyond KINETIC_SPAN_MAX the account
 *              did not hold. Written by App at the end of every tick, read by the embedding host (PLAN_ASE_TICK T.4
 *              point 4); both stay 0 in operation (AC-AVT-KERNEL-0005).
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    property/temporal/schedule/timing
 * @parity      server_only
 * @design      DSGN_016
 * @usecase     usecase:100357 - run the tick loop
 * @created     2026-12-06
 * @modified    2026-12-06
 * @version     00.01.13.00064 [feat]
 *
 * Copyright (c) Jan Ohlmann. All rights reserved.
 * Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
 * SPDX-License-Identifier: LicenseRef-ASE-LIC
 *
 * ECS COMPONENT COMPLIANCE
 *
 * [ ] DATA fields ONLY - No methods
 * [ ] NO .cpp file - Header-only
 * [ ] Zero-initialized fields
 * [ ] Single responsibility
 */

#include <cstdint>

namespace ase::ecs {

/**
 * EcsAppStaNetComponent - Net of the Kinetic account after the last tick (Singleton)
 *
 * The counters belong to the tick scheduler, which is private to App; App writes them here once per tick, beside
 * EcsAppStaTickComponent, so a host reads the net itself and never derives it from a condition of its own.
 */
struct EcsAppStaNetComponent {
    double span_dropped_s = 0.0;  // real seconds beyond KINETIC_SPAN_MAX the Kinetic account did not hold (s)
    uint64_t cap_hits = 0;        // ticks in which the net KINETIC_STEPS_MAX held whole steps back
};

}  // namespace ase::ecs
