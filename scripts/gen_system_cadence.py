#!/usr/bin/env python3
"""
gen_system_cadence - write the Takt-Katalog of every system the units register at the scheduler

@file        gen_system_cadence.py
@brief       gen_system_cadence - generate core/ase-ecs/data/system_cadence.json from the registrations in the tree
@description Reads every app.add_system<C>(Schedule::S) and add_system_with<C>(Schedule::S) in the sources of the
             units below core, kernel, modules, plugins, adapter and shared (tests and build folders left out), and
             the name each class C gives itself (System::name(), the literal of name() const override), and writes
             data/system_cadence.json: one entry per system name with its unit, its schedule, its tier
             (ARCH_ASE_SCHEDULE 2.1 Complete Schedule Table), its rate in ticks of its tier, its reason and the place
             of its registration (file:line and class). PLAN_ASE_TICK T.7, AC-AVT-ECS-0006: every system the start
             world registers has an entry under its name; the acceptance program of ase-kernel matches the names it
             reads from the host port host.systems against the quoted names of this file.
             THE GENERATOR KEEPS WHAT WAS DECIDED: an entry already in the catalog with a rate above 1 keeps its rate
             and its reader (file:symbol of the system that reads what the slower system writes); an entry with a
             rate above 1 and no reader stops the run, since a slower rate stands only with a proven reader. Every
             other system runs every tick of its tier (rate 1). The object "tiers" (the share of the pass budget per
             tier, set from measurement) is carried over unchanged. A system no unit registers any more leaves the
             catalog. A name two units register is one entry naming both units.

@module      ase-ecs
@layer       5 (Tools)
@category    scripts
@design      DSGN_016
@usecase     usecase:100357 - run the tick loop
@actor       Entity Registry Steward (ENTIREGSTE)
@created     2026-12-06
@modified    2026-12-06
@version     1.0.1

Copyright (c) Jan Ohlmann. All rights reserved.
Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
SPDX-License-Identifier: LicenseRef-ASE-LIC
"""
import json
import pathlib
import re
import sys

UNIT_DIR = pathlib.Path(__file__).resolve().parent.parent
ROOT = UNIT_DIR.parent.parent
OUTPUT_PATH = UNIT_DIR / "data" / "system_cadence.json"
UNIT_ROOTS = ("core", "kernel", "modules", "plugins", "adapter", "shared")
# Folders left out at every depth; the build output of a unit only at its top (systems/domain/build/ is source).
SKIPPED_DIRS = {"tests", "test", "_deps", ".git", "node_modules", "__pycache__", "worktrees"}
SKIPPED_TOP_DIRS = {"build"}
SOURCE_SUFFIXES = (".hpp", ".cpp", ".h")
# A comment, cut out before the scan so a word "class" or a registration in a doc comment counts for nothing; the
# newlines stay, so a line number still names the line of the file.
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)

# A registration at the scheduler; the class may carry its namespace.
REGISTRATION = re.compile(
    r"add_system(?:_with)?<\s*([A-Za-z_][A-Za-z0-9_:]*)\s*>\s*\(\s*(?:ase::)?(?:ecs::)?Schedule::([A-Za-z]+)")
# The head of a class or struct definition, and the literal its name() returns.
CLASS_HEAD = re.compile(r"\b(?:class|struct)\s+([A-Za-z_][A-Za-z0-9_]*)\b[^;{(]*\{")
NAME_LITERAL = re.compile(r"name\(\)\s*const\s*(?:noexcept\s*)?(?:override|final)?\s*(?:override|final)?\s*\{\s*"
                          r"return\s*\"([^\"]+)\"")

# ARCH_ASE_SCHEDULE 2.1 Complete Schedule Table: the tier of each schedule; a schedule of no listed tier is its own.
TIER_OF = {
    "Reception": "Frame", "Ingestion": "Frame", "Integration": "Frame", "Production": "Frame",
    "Conclusion": "Frame", "Dynamics": "Kinetic", "Kinematics": "Kinetic", "Collision": "Kinetic",
    "Transmission": "Reactive", "Synchronization": "Reactive", "Perception": "Tactical", "Reaction": "Tactical",
    "Navigation": "Tactical", "Evaluation": "Tactical", "Deliberation": "Adaptive", "Aggregation": "Adaptive",
    "Correlation": "Adaptive", "Coordination": "Adaptive", "Modulation": "Progressive",
    "Regulation": "Progressive", "Adaptation": "Progressive", "Dissemination": "Cyclic",
    "Preservation": "Cyclic", "Observation": "Cyclic", "Accumulation": "Gradual", "Consolidation": "Gradual",
    "Maintenance": "Incremental", "Reconciliation": "Incremental", "Maturation": "Ambient",
    "Degradation": "Ambient",
}
EVERY_TICK_REASON = "runs every tick of its tier: a slower rate stands only with a proven reader"


def unit_folders():
    """Every unit folder below the unit roots: <root>/<unit>."""
    for top in UNIT_ROOTS:
        base = ROOT / top
        if base.is_dir():
            for folder in sorted(base.iterdir()):
                if folder.is_dir() and not folder.name.startswith("."):
                    yield folder


def source_files(folder):
    """The sources of one unit, tests and build output left out."""
    stack = [folder]
    while stack:
        current = stack.pop()
        for entry in sorted(current.iterdir()):
            if entry.is_dir():
                top_skip = current == folder and entry.name in SKIPPED_TOP_DIRS
                if entry.name not in SKIPPED_DIRS and not top_skip and not entry.name.startswith("."):
                    stack.append(entry)
            elif entry.suffix in SOURCE_SUFFIXES:
                yield entry


def scan():
    """Registrations (unit, class, schedule, place) and the name literal of every class, per unit and over all."""
    registrations = []
    names_by_unit = {}
    names_any = {}
    for folder in unit_folders():
        unit = folder.name
        names = names_by_unit.setdefault(unit, {})
        for path in source_files(folder):
            raw = path.read_text(encoding="utf-8", errors="replace")
            text = COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), raw)
            heads = [(m.start(), m.group(1)) for m in CLASS_HEAD.finditer(text)]
            for literal in NAME_LITERAL.finditer(text):
                owner = None
                for start, cls in heads:
                    if start >= literal.start():
                        break
                    owner = cls
                if owner is not None:
                    names.setdefault(owner, literal.group(1))
                    names_any.setdefault(owner, literal.group(1))
            for found in REGISTRATION.finditer(text):
                line = text.count("\n", 0, found.start()) + 1
                registrations.append((unit, found.group(1).split("::")[-1], found.group(2),
                                      "%s:%d" % (path.relative_to(ROOT).as_posix(), line)))
    return registrations, names_by_unit, names_any


def load_catalog():
    if not OUTPUT_PATH.is_file():
        return {}
    return json.loads(OUTPUT_PATH.read_text(encoding="utf-8"))


def build(registrations, names_by_unit, names_any, before):
    """The new catalog: entries per system name, decisions of the catalog before kept, tiers carried over."""
    kept = before.get("systems", {})
    systems = {}
    unnamed = []
    for unit, cls, schedule, place in registrations:
        name = names_by_unit.get(unit, {}).get(cls) or names_any.get(cls)
        if name is None:
            unnamed.append("%s (%s)" % (cls, place))
            name = cls
        entry = systems.get(name)
        if entry is None:
            entry = {"units": [], "schedule": schedule, "tier": TIER_OF.get(schedule, schedule), "rate": 1,
                     "reason": EVERY_TICK_REASON, "registered": "%s %s" % (place, cls)}
            old = kept.get(name, {})
            if int(old.get("rate", 1)) > 1:
                if not old.get("reader"):
                    raise SystemExit("gen_system_cadence: %s has rate %s and no reader; a slower rate stands only "
                                     "with a proven reader (file:symbol)" % (name, old.get("rate")))
                entry["rate"] = int(old["rate"])
                entry["reader"] = old["reader"]
                entry["reason"] = old.get("reason", entry["reason"])
            systems[name] = entry
        if unit not in entry["units"]:
            entry["units"].append(unit)
    catalog = {
        "_comment": "GENERATED by core/ase-ecs/scripts/gen_system_cadence.py from the registrations in the tree "
                    "(PLAN_ASE_TICK T.7, AC-AVT-ECS-0006). A rate above 1 is decided here, with its reader; re-run "
                    "the generator after any registration changes.",
        "_usecase": "usecase:100357 - run the tick loop",
        "tiers": before.get("tiers", {}),
        "systems": {name: systems[name] for name in sorted(systems)},
    }
    return catalog, unnamed


def main(argv):
    check = "--check" in argv
    registrations, names_by_unit, names_any = scan()
    catalog, unnamed = build(registrations, names_by_unit, names_any, load_catalog())
    content = json.dumps(catalog, indent=1, ensure_ascii=False) + "\n"
    print("registrations %d, systems %d, without a name() literal %d" % (
        len(registrations), len(catalog["systems"]), len(unnamed)))
    for row in unnamed[:20]:
        print("  no literal: %s" % row)
    current = OUTPUT_PATH.read_text(encoding="utf-8") if OUTPUT_PATH.is_file() else ""
    if check:
        print("catalog %s" % ("current" if current == content else "stale"))
        return 0 if current == content else 1
    if current != content:
        OUTPUT_PATH.parent.mkdir(parents=True, exist_ok=True)
        OUTPUT_PATH.write_text(content, encoding="utf-8")
    print("wrote %s (%d bytes)" % (OUTPUT_PATH.relative_to(ROOT).as_posix(), len(content)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
