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
             tier, set from measurement) is carried over unchanged, unless --tiers=<measurement.json> names one or
             more measurements (ms_per_run per tier, as data/probes/ecs0007_tier_runs_1600.py writes them): then the
             shares are derived anew by the rule of its _source (ms per run / sum of the means times the pass budget
             1/30 s) and _source names the measurement. A system no unit registers any more leaves the catalog. A
             name two units register is one entry naming both units.
             THE COST OF A ROUND (register B4413, ARCH_ASE_SCHEDULE 6.1a rule 0): an entry of Dissemination carries
             round_us, the microseconds its system takes in one round. The plan of the slices weighs a chain by it, so
             one build lays every chain into the same slice on every machine and in every round. It is carried over
             unchanged, unless --round-cost=<measurement.json> names a measurement
             (data/probes/diss_fixed_plan_1530.py writes one from an adapter output, the median over its rounds of
             play); gen_system_access.py compiles it into the access table.

@module      ase-ecs
@layer       5 (Tools)
@category    scripts
@design      DSGN_016
@usecase     usecase:100357 - run the tick loop
@actor       Entity Registry Steward (ENTIREGSTE)
@created     2026-12-06
@modified    2026-12-21
@version     1.0.4

Copyright (c) Jan Ohlmann. All rights reserved.
Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
SPDX-License-Identifier: LicenseRef-ASE-LIC
"""
import concurrent.futures
import json
import os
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
# The pass budget the shares of the tiers divide (AC-AVT-ECS-0007, AC-AVT-KERNEL-0002: one pass in 1/30 s).
PASS_BUDGET_S = 1.0 / 30.0
# The schedule App::run_schedule lays over several passes: the plan of its slices weighs a system by its round_us.
ROUND_SCHEDULE = "Dissemination"
# The order the tiers stand in the catalog: the order of ARCH_ASE_SCHEDULE 2.1.
TIER_ORDER = ("Frame", "Kinetic", "Reactive", "Tactical", "Adaptive", "Progressive", "Cyclic", "Gradual",
              "Incremental", "Ambient")
SHARE_RULE = ("share_s = ms per run / %.1f times the pass budget 1/30 s, so the shares sum to 1/30 s and every tier "
              "carries the same factor over its share (T.7 point 7, AC-AVT-ECS-0007). A tier without a measured run "
              "(%s) names no share and is held to the whole budget.")


def measured_tiers(paths):
    """The object "tiers" derived from the measurements at `paths` (each {"ms_per_run": {tier: ms}, "host", "taken",
    "passes_used", "cores"}): the mean ms per run of each tier over the measurements, its share of the pass budget by
    the rule SHARE_RULE, and a _source naming place, time, passes and every mean."""
    runs = [json.loads(pathlib.Path(path).read_text(encoding="utf-8")) for path in paths]
    names = {tier for run in runs for tier in run.get("ms_per_run") or {}}
    means = {}
    for tier in names:
        values = [float(run["ms_per_run"][tier]) for run in runs if tier in (run.get("ms_per_run") or {})]
        means[tier] = sum(values) / len(values)
    total = sum(means.values())
    if total <= 0.0:
        raise SystemExit("gen_system_cadence: the measurements %s name no ms per tier run" % ", ".join(paths))
    order = [tier for tier in TIER_ORDER if tier in means] + sorted(set(means) - set(TIER_ORDER))
    unmeasured = [tier for tier in TIER_ORDER if tier not in means and tier != "Ambient"]
    hosts = sorted({str(run.get("host") or "?") for run in runs})
    taken = sorted(str(run.get("taken") or "?") for run in runs)
    source = ("measure run%s %s on %s, %s, %d tier_share run%s of build/unit-acceptance/tree/bin/"
              "ase-kernel-acceptance-test on the budget cores %s, the cycle measure line of each pass read by "
              "data/probes/ecs0007_tier_runs_1600.py, %d passes from the second pass on, ms per tier run %s (sum %.1f). "
              % ("s" if len(runs) > 1 else "", " and ".join(taken), ", ".join(hosts),
                 ", ".join(str(path) for path in paths), len(runs), "s" if len(runs) > 1 else "",
                 ", ".join(sorted({str(run.get("cores") or "-") for run in runs})),
                 sum(int(run.get("passes_used") or 0) for run in runs),
                 ", ".join("%s %.2f" % (tier, means[tier]) for tier in order), total))
    tiers = {"_source": source + SHARE_RULE % (total, ", ".join(unmeasured) or "none")}
    for tier in order:
        tiers[tier] = {"share_s": round(means[tier] / total * PASS_BUDGET_S, 7)}
    return tiers


def lay_round_cost(catalog, path):
    """Lays the measured microseconds per round of `path` ({"round_us": {system: us}, "taken", "host", "rounds", "by"})
    into the entries of ROUND_SCHEDULE as whole microseconds of at least 1. An entry the measurement does not name keeps
    the number it has. Answers the number of entries laid and the names no entry of that schedule carries."""
    run = json.loads(pathlib.Path(path).read_text(encoding="utf-8"))
    laid = 0
    strange = []
    for name, taken in sorted((run.get("round_us") or {}).items()):
        entry = catalog["systems"].get(name)
        if entry is None or entry["schedule"] != ROUND_SCHEDULE:
            strange.append(name)
            continue
        entry["round_us"] = max(1, int(round(float(taken))))
        laid += 1
    if laid == 0:
        raise SystemExit("gen_system_cadence: the measurement %s names no system of %s" % (path, ROUND_SCHEDULE))
    catalog["round"] = {"_source": "%s on %s, %d rounds, read by %s: microseconds per round of each system of %s" % (
        run.get("taken") or "?", run.get("host") or "?", int(run.get("rounds") or 0), run.get("by") or "?",
        ROUND_SCHEDULE)}
    return laid, strange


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


TEXTS = {}  # file → its text, read once for this scan and for every reader of gen_system_access.py (F2124)


def read_source(path):
    """A source file's text, read once per run: the scan reads every unit source, and gen_system_access.py reads the
    same files again through this dictionary (F2124: 72859 reads of 2026-12-18 22:39, every unit source twice)."""
    text = TEXTS.get(path)
    if text is None:
        text = path.read_text(encoding="utf-8", errors="replace")
        TEXTS[path] = text
    return text


def preload(paths):
    """Reads the files on as many threads as the operating system grants the run: a read waits on the file system and
    lets the others go on (F2124, profile of 2026-12-18 22:47: 36927 reads, 11.3 s in the read itself, one by one).
    The texts land in TEXTS, so every later reader finds them there."""
    missing = [path for path in paths if path not in TEXTS]
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        for path, text in zip(missing, pool.map(
                lambda path: path.read_text(encoding="utf-8", errors="replace"), missing)):
            TEXTS[path] = text


def scan():
    """Registrations (unit, class, schedule, place) and the name literal of every class, per unit and over all."""
    registrations = []
    names_by_unit = {}
    names_any = {}
    sources = [(folder, list(source_files(folder))) for folder in unit_folders()]
    preload([path for _, paths in sources for path in paths])
    for folder, paths in sources:
        unit = folder.name
        names = names_by_unit.setdefault(unit, {})
        for path in paths:
            raw = read_source(path)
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
            if schedule == ROUND_SCHEDULE and old.get("round_us"):
                entry["round_us"] = old["round_us"]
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
        "round": before.get("round", {}),
        "systems": {name: systems[name] for name in sorted(systems)},
    }
    return catalog, unnamed


def main(argv):
    check = "--check" in argv
    measurements = [word.split("=", 1)[1] for word in argv if word.startswith("--tiers=")]
    registrations, names_by_unit, names_any = scan()
    catalog, unnamed = build(registrations, names_by_unit, names_any, load_catalog())
    if measurements:
        catalog["tiers"] = measured_tiers(measurements)
        print("tiers derived from %d measurement(s): %s" % (len(measurements), ", ".join(
            "%s %.7f" % (tier, value["share_s"]) for tier, value in catalog["tiers"].items() if tier != "_source")))
    for path in (word.split("=", 1)[1] for word in argv if word.startswith("--round-cost=")):
        laid, strange = lay_round_cost(catalog, path)
        print("round cost laid for %d systems of %s, named by no entry of it %d: %s" % (
            laid, ROUND_SCHEDULE, len(strange), ", ".join(strange[:10])))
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
