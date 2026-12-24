#!/usr/bin/env python3
"""
gen_system_access - derive what every registered system reads and writes, from its own code

@file        gen_system_access.py
@brief       gen_system_access - generate the access sets of every registered system for the parallel scheduler
@description Takes the registrations the cadence generator finds (gen_system_cadence.scan: unit, class, schedule,
             place) and reads, for every class, the body of its tick and every function of the same file that tick
             calls, transitively. From that code alone it derives the access set of the system (F2079, 05-TASKREGISTER
             lines 786-792, operator order 2026-12-17 17:48):
             - the storages it reads (view, get, try_get, all_of, any_of) and the storages it writes (emplace, remove,
               patch, replace, clear, insert, a group, or a change through a reference, pointer or binding the code
               took from a get, a try_get or a view); a storage handed out by registry.storage<T>() is judged by its
               uses (storage_handle): contains, find, size and the iterators read T, get changes a value in place and
               fires no listener, every other member and a handle passed on is a write that fires the signals of T;
               a sort or compact reorders T and fires no listener (STORAGE_QUIET);
             - the context entries it reads and writes (ctx find/get/contains and a change through what they return;
               ctx emplace/insert_or_assign/erase also write the context map itself, "<map>");
             - its hub access, read or write, by the verb of the hub or sdk function it calls (the names are read from
               the declarations in modules/ase-hub/include/ase/hub and modules/ase-sdk/include/ase/sdk);
             - whether it creates entities: a registry.create on its lane writes the entity storage and runs the
               construct listeners there, which write the hub; a create through the lane journal and a hub row create
               take a place laid free before the level and go live at its end, so they write neither on the lane;
             - whether it must run alone: it destroys entities (the destroy listeners of the entity storage write the
               hub), connects storage listeners, keeps a static or thread_local, calls a registry member whose access
               is not classified, hands the registry to a function of another file whose code it cannot see, touches a
               hub row it laid in the same tick past the lane journal (FreshRows), or no tick body is found. What the
               code does not show is never assumed harmless.
             Writes core/ase-ecs/data/system_access.json (the sets by name, for reading) and
             core/ase-ecs/src/internal/system_access_table.cpp (the same sets as FNV-1a hashes, the hash of
             entt::hashed_string, compiled into ase-ecs and read by App::run_schedule). The rights block of the
             generated file is taken from the head of this file. No list is kept by hand: run the generator again
             after any change of a system; --check reports a stale table and exits 1.
             THE SYSTEMS OF THE ACCEPTANCE PROGRAMS (F2079 6a, migration 8): the systems <unit>/tests/
             test_*_acceptance.cpp registers are read as well, so a scenario of the parallel schedule (AC-AVT-ECS-0018
             to 0023) ticks its systems by their rows and not alone for want of one. A class template over one integer
             parameter (LaneWorkSystem<N>) is read once per instance of the std::make_integer_sequence its registering
             fold runs over, under the name its label() builds, and a storage whose template argument the constants of
             the file fix is named as app.cpp refresh_present names it at run time: ParCell<3>.
             THE NEW STATE (F2079 6d, rule 2): a call of ecs::next<T>(registry, e) (pass_state.hpp) reads T and writes
             the storage of the new state of T, named T@next, so the owner of T and every reader of T stand in one
             level; the App lays the new state into T after the run of the schedule.
             THE DEPFILE (P1105 B4 at build time): --depfile PATH --depfile-target NAME writes a make rule naming
             every file a run reads (the sources and headers of the units under the tree roots, the acceptance
             programs, this generator, the cadence generator gen_system_cadence.py, the row catalogue, the catalogue
             of the cadences) and every folder a later file could be laid into, so the build step reruns on a change
             or a new file without a glob in the CMakeLists.
             THE COST OF A ROUND (register B4413): every row carries round_us of its entry in
             data/system_cadence.json, 0 without one; app.cpp weighs the chains of the slice plan by it.

@module      ase-ecs
@layer       5 (Tools)
@category    scripts
@design      DSGN_016
@usecase     usecase:100357 - run the tick loop
@actor       Entity Registry Steward (ENTIREGSTE)
@created     2026-12-17
@modified    2026-12-22
@version     1.28.2

Copyright (c) Jan Ohlmann. All rights reserved.
Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
SPDX-License-Identifier: LicenseRef-ASE-LIC
"""
import concurrent.futures
import concurrent.futures.process
import importlib.util
import json
import multiprocessing
import os
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
_SPEC = importlib.util.spec_from_file_location("gen_system_cadence", HERE / "gen_system_cadence.py")
CADENCE = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(CADENCE)

ROOT = CADENCE.ROOT
JSON_PATH = CADENCE.UNIT_DIR / "data" / "system_access.json"
TABLE_PATH = CADENCE.UNIT_DIR / "src" / "internal" / "system_access_table.cpp"
HUB_HEADER_DIRS = (ROOT / "modules/ase-hub/include/ase/hub", ROOT / "modules/ase-sdk/include/ase/sdk")
LISTENER_ROOTS = ("core", "kernel", "modules", "plugins", "shared", "servers")
LISTENER_DECL = re.compile(r"\bon_(?:construct|destroy|update)\s*<\s*(?:[\w:]+::)?([A-Z]\w*)\s*>")
# The rights block of the generated table: the last three lines of the head of this file.
RIGHTS = [line for line in __doc__.strip().splitlines() if line.strip()][-3:]

STRING = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'')
TICK_DEF = re.compile(r"\b([A-Za-z_]\w*)\s*::\s*tick\s*\(")
INLINE_TICK = re.compile(r"\bvoid\s+tick\s*\(")
REGISTRY_PARAM = re.compile(r"\b(?:ase::)?(?:ecs::)?(?:Registry|entt::registry)\s*&\s*([A-Za-z_]\w*)")
REGISTRY_DECL = re.compile(r"\b([a-z_]\w*)\s*\(\s*(?:const\s+)?(?:ase::)?(?:ecs::)?(?:Registry|entt::registry)\s*&")
# anchored at the start of a word (F2117): without (?<!\w) every name that is no call was tried again from each of its
# inner letters, and its tail fails on the same next sign as the whole name, so the anchor drops only failed tries
CALL = re.compile(r"(?<!\w)((?:[A-Za-z_]\w*\s*::\s*)*[A-Za-z_]\w*)\s*(?:<[^;(){}]*>)?\s*\(")
# the explicit journal of ase-ecs (journal.hpp ecs::journal) and the verbs of its Journal; a verb with a type names the
# storage it changes at the level end
JOURNAL_CALL = "journal"
# the bulk door over the same lane journal (journal_bulk.hpp ecs::journal_bulk, register P1226): its create and emplace
# are the verbs of Journal and wait for the level end the same way. Followed into its header body, its constructor
# JournalBulk(registry) read as a registry handed to another file and ran its caller alone (AC-AVT-ECS-0022)
JOURNAL_BULK_CALL = "journal_bulk"
# the new state of a kept type (pass_state.hpp ecs::next<T>): a write of the storage of the new state, never of T
PASS_STATE_CALL = "next"
PASS_STATE_MARK = "@next"
JOURNAL_VERB = r"\s*(?:\.|->)\s*(create|destroy_holders|destroy|drop|defer|emplace|remove|erase|clear)\b\s*(<)?"
# A JOURNAL HANDED ON IS THE SAME JOURNAL (register B4380): a helper takes it as a parameter (sdk::Journal& journal), a
# hub walk hands it through the pointer of its callback (*static_cast<sdk::Journal*>(user)). Read only where
# journal(registry) was called, FloraHubGrndChgSyncSystem and FloraHubChnkSpecSyncSystem counted as no creators, got no
# birth slice, and every create they made was refused
JOURNAL_PARAM = re.compile(r"\b(?:\w+\s*::\s*)*Journal\s*[&*]\s*([A-Za-z_]\w*)\s*(?=[,)])")
JOURNAL_CAST = re.compile(r"(?:\b([A-Za-z_]\w*)\s*=\s*\*?\s*)?\bstatic_cast\s*<\s*(?:\w+\s*::\s*)*Journal\s*\*\s*>\s*\(")
JOURNAL_PARAMETERS = {}  # the names of the journal parameters by function body, booked by function_bodies
KEYWORDS = {"if", "for", "while", "switch", "catch", "return", "sizeof", "alignof", "decltype", "static_cast",
            "reinterpret_cast", "const_cast", "dynamic_cast", "noexcept", "static_assert", "defined", "assert"}
STORAGE_READ = {"view", "get", "try_get", "all_of", "any_of", "none_of", "storage", "contains", "ctx"}
STORAGE_WRITE = {"emplace", "emplace_or_replace", "get_or_emplace", "insert", "remove", "erase", "clear", "patch",
                 "replace", "compact", "sort", "group", "erase_if"}
# the writes that reorder or pack a storage without a listener: EnTT 3.13 sigh_mixin (entity/mixin.hpp) publishes only
# from pop, pop_all, try_emplace, emplace, insert and patch; sort, sort_as and compact move elements and publish nothing
STORAGE_QUIET = {"compact", "sort", "sort_as", "sort_n"}
# the members of a handed-out storage (registry.storage<T>()) that only read it, and those that hand out a value the
# code may change in place, which fires no listener of T; any other member, or a handle passed on, fires its signals
POOL_READ = {"contains", "find", "size", "empty", "begin", "end", "cbegin", "cend", "rbegin", "rend", "crbegin",
             "crend", "data", "index", "capacity", "type", "info", "policy", "free_list"}
POOL_IN_PLACE = {"get", "value", "get_as_tuple", "each", "reach", "raw"} | STORAGE_QUIET
ENTITY_READ = {"valid", "current", "alive", "version", "orphan", "released"}
LISTENER = {"on_construct", "on_destroy", "on_update"}
HUB_NAMESPACES = ("hub", "sdk")
HUB_READ_VERB = re.compile(r"^(get|try_get|exists|is_|has_|find|count|read|row_each|row_count|mark_each|each|peek|"
                           r"size|list|"
                           r"row_has|with_row|without_row|"
                           r"lookup|key|kind|owner|value_id|generation|declared|measured|range|first|next)")
QUIET_NAMESPACES = ("log", "math", "utils", "containers", "std", "entt", "types")
# the hub row functions that lay the void storage of their last argument on first use (row_storage)
# a withdrawal waits for the level end (api.cpp row_withdraw, B4349), yet it names the storage of its kind as a read:
# an adoption (row_adopt) enters that storage at once and answers from it whether the row stands, so an adopter of the
# kind beside the withdrawer would find a row that leaves at the level end
ROW_STORAGE_READ = {"with_row", "without_row", "row_withdraw", "row_count"}
# the hub functions that take a row out of every storage holding it (api.cpp row_release): they hand a row, not a
# key, so their keys are the kinds of row the code of the system names (release_keys)
ROW_RELEASE = {"row_release"}
# the change counters of the hub (generation.hpp): they answer whether something moved and hand no value. A hub write kept
# on a lane counts them at the level end, so an ask beside a writer of its level meets the write in the next pass, and
# the values it then reads are booked by their own calls (B4342). The book stands once the lane journal is laid.
GENERATION_ASK = {"generation", "generation_book", "generation_moved", "keys_moved"}
ROW_CATALOGUE = ROOT / "modules/ase-hub/data/hub_rows.json"
ROW_KINDS = []


def row_kinds():
    """The row catalogue of ase-hub as two maps, read once: every kind, mark and field id to the kinds it belongs to,
    and every kind to its marks and fields. A missing catalogue maps nothing, so every release stays open."""
    if ROW_KINDS:
        return ROW_KINDS[0]
    owner, members = {}, {}
    if ROW_CATALOGUE.is_file():
        catalogue = json.loads(ROW_CATALOGUE.read_text(encoding="utf-8"))
        for row in catalogue.get("rows", ()):
            if not isinstance(row, dict) or not row.get("kind"):
                continue
            kind = row["kind"]
            names = {kind} | set(row.get("marks") or ()) | {f["id"] for f in row.get("fields") or () if f.get("id")}
            members[kind] = names
            for name in names:
                owner.setdefault(name, set()).add(kind)
    ROW_KINDS.append((owner, members))
    return ROW_KINDS[0]
# an adoption changes the storage of its kind at once, also on a lane: the hub systems that gather rows in a kind and walk
# that kind behind it in the same tick (HubThrsBioLowSystem, HubNetRdyDrnSystem) read their own adoption
ROW_STORAGE_WRITE = {"row_adopt"}
# a row or a mark laid on a lane waits in the lane journal (api.cpp row_create, row_create_n, row_tag, B4368): the level
# reads the kind of its start, and the level end lays every row in the serial place of its system. The storage is a
# journal write of the system and no write of the level; the kind stays among its hub writes, so a reader of the kind
# in a unit that is not converted still waits for it
ROW_STORAGE_KEPT = {"row_create", "row_create_n", "row_tag", "row_fill_tag", "row_fill_untag", "row_fill_untag_all",
                    "row_fill_retire"}
# the mark doors of the row fill (api.cpp row_fill_tag, row_fill_untag, row_fill_untag_all, row_fill_retire, B4368):
# on a lane each hands its mark or kind, the last argument, to the lane journal as row_tag does; the untag of every row
# of a mark walks the storage of that mark first, so it reads it as well
ROW_FILL_MARK = {"row_fill_tag", "row_fill_untag", "row_fill_untag_all", "row_fill_retire"}
ROW_FILL_WALK = {"row_fill_untag_all"}
# the hub functions that lay a batch of rows of one kind with one mark (api.cpp row_create_n: kind and mark are its
# second and third argument, its last one is the list it hands the rows back in)
ROW_CREATE_BATCH = {"row_create_n"}
# the row fill of the hub (row_fill.hpp): the begin looks up the lane once and names no key; each field write takes the
# fill in place of the registry and names its field, the second argument behind the fill (B4321); a run of fields
# (row_fill_f32_run) hands their keys in a list, resolved as every handed name is (resolve_keys, B4368)
ROW_FILL_BEGIN = {"row_fill_begin"}
ROW_FILL_WRITE = {"row_fill_u32", "row_fill_f32", "row_fill_u64", "row_fill_f32_run"}
# the close of the fill (api.cpp row_fill_end): it lets the owners of the filled rows rise and names no key, so the fill
# handed to it reaches no code of another key (fill_escapes, B4368)
ROW_FILL_CLOSE = {"row_fill_end"}
# the branch of a row-fill door that runs off a lane only: the fill holds its value books when its lane is 0, and
# the mark doors ask the lane of the fill or of its journal hold (api.cpp row_fill_untag_all: fill.hold.lane == 0u)
OFF_LANE_BRANCH = re.compile(r"\bif\s*\(\s*fill\s*\.\s*(?:values\s*!=\s*nullptr|(?:hold\s*\.\s*)?lane\s*==\s*0u?)"
                             r"\s*\)\s*\{")
# the branch of a row-fill door that runs on a lane only
LANE_ONLY_BRANCH = re.compile(r"\bif\s*\(\s*fill\s*\.\s*lane\s*!=\s*0u?\s*\)\s*\{")
MUTATION = (r"\s*(?:\.|->)\s*\w+(?:\s*\[[^\]]*\])*(?:\s*\.\s*\w+(?:\s*\[[^\]]*\])*)*\s*"
            r"(?:=(?!=)|\+=|-=|\*=|/=|%=|\|=|&=|\^=|<<=|>>=|\+\+|--)")
BOUND = re.compile(r"(const\s+)?(?:auto|[\w:]+)\s*[&*]{1,2}\s*([A-Za-z_]\w*)\s*=\s*[^;=]*$")
# the name list of a structured binding (auto [entity, own, other]): its commas are no call, so a slot it declares is
# never handed on there (F2079 6a: every middle slot read as a write, DetOwnerSystem<N> wrote DetCell<N>)
BINDING_LIST = re.compile(r"\bauto\s*&{0,2}\s*\[[^\]]*\]")
BINDINGS_BLANKED = {}
# the members between a name and the call or the argument end it reaches: tape->events.push_back(...) changes what
# tape points to as tape->clear() does, and use(tape->events) may take the member by reference. Once a declaration no
# longer counts as a write (declared_at), a write through a member chain must be seen here (F2079: the SliceTape of
# AC-AVT-ECS-0015 lost its writers, its systems shared a level and its vector was freed twice)
MEMBER_CHAIN = r"(?:\s*(?:\.|->)\s*\w+(?:\s*\[[^\]]*\])*)*"
# the container queries that change nothing: tape->rows.size() reads the bus as tape->rows[k] does (HUB-0012); a member
# handed to a call by value reads, by address (&tape->slot) it may be written
CONST_QUERY = r"(?:size|empty|capacity|count|contains|length|cbegin|cend)\b"

FLAG_EXCLUSIVE = 1
FLAG_HUB_READ = 2
FLAG_HUB_WRITE = 4
FLAG_CREATES = 8
FLAG_HUB_READ_OPEN = 16
FLAG_HUB_WRITE_OPEN = 32
# ARCH_ASE_SCHEDULE 6.1a migration step 1 (P1105 B2): every system of its unit is converted, so run_after orders
# nothing for it and its level comes from its access alone
FLAG_CONVERTED = 64
# a hashed key literal in a hub call; a name that stands for literals resolves through HandedKeys
HASHED = re.compile(r'"([^"\\]+)"_hs')
IDENTIFIER = re.compile(r"(?<![\w:.>])([A-Za-z_]\w*)(?![\w(])")
# the hub functions that create a row entity inside the call and hand it back: their caller creates entities. row_adopt
# files an entity that stands already and creates none; its entity read comes from its body (door_entity_reads)
ROW_CREATE = {"row_create", "row_create_n"}
HUB_TYPE_DECL = re.compile(r"\bstruct\s+(Hub\w*(?:Component|Tag))\b")
HUB_TYPE_NAME = re.compile(r"\b(Hub\w*(?:Component|Tag))\b")


def fnv1a(text):
    """The 32-bit FNV-1a hash, the value entt::hashed_string gives the same bytes."""
    value = 2166136261
    for byte in text.encode("utf-8"):
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def blank(text):
    """The text without comments and string contents; line breaks stay, so places stay countable. A hashed literal
    ("HUB_X"_hs) keeps its content: it names the storage a hub row function lays (row_storage)."""
    text = CADENCE.COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)
    return STRING.sub(lambda m: m.group(0) if m.string.startswith("_hs", m.end()) else '""', text)


def last_argument(args):
    """The last top-level argument of a call, args being its text from the open to the closing parenthesis."""
    depth, start = 0, 1
    for index, ch in enumerate(args):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 1:
            start = index + 1
    return args[start:len(args) - 1].strip()


def row_storage(name, args, access):
    """A hub row function names the void storage of its last argument (api.hpp with_row, without_row; api.cpp
    row_adopt, row_create, row_tag). A hashed literal names that storage: its system reads it or adopts into it, and
    ticks alone until the storage exists (app.cpp storages_ready); a door of ROW_STORAGE_KEPT changes it at the level
    end only, which lays a missing storage itself. A computed id names a storage HubIniMgrSystem
    laid before the first pass (on_start STEP 1b, every kind and mark of hub_rows.json, F2079 package 4.6 and 8b);
    on a lane the door refuses an id that stands laid nowhere (api.cpp row_tag, with_row). It names no key the plan
    can compare, so it meets every hub user as an open key does, side by side with every other system. A batch create
    (ROW_CREATE_BATCH) names two storages, its kind and its mark, and hands the rows back in its last argument."""
    named = top_arguments(args)[1:3] if name in ROW_CREATE_BATCH else [last_argument(args)]
    for argument in named:
        literal = re.fullmatch(r'"([^"\\]+)"_hs(?:\s*\.\s*value\s*\(\s*\))?', argument)
        if literal is None:
            if name in ROW_STORAGE_READ:
                access.hub_read_open = True
            else:
                access.hub_write_open = True
            access.open_why("hands a computed row storage id to hub::%s" % name)
            continue
        if name in ROW_STORAGE_KEPT:
            access.journal_writes.add(literal.group(1))
            if name in ROW_FILL_WALK:
                access.reads.add(literal.group(1))
            continue
        (access.reads if name in ROW_STORAGE_READ else access.writes).add(literal.group(1))


def fill_escapes(body, at, end):
    """Whether the row fill begun at `at` (its call ends before `end`) reaches code other than the field writes of the
    hub: it is bound to no name, or its name stands anywhere but as the first argument of a field write. What such code
    writes through the fill the body does not name, so its system writes an open key (B4321). A lambda of the body that
    captures the fill by its own name (&fill) hands it to no other code: its text stands in the body and is counted."""
    bound = re.search(r"([A-Za-z_]\w*)\s*=\s*(?:ase\s*::\s*)?$", body[max(0, at - 120):at])
    if bound is None:
        return True
    name, rest = bound.group(1), body[end:]
    uses = len(re.findall(r"\b%s\b" % re.escape(name), rest))
    doors = ROW_FILL_WRITE | ROW_FILL_MARK | ROW_FILL_CLOSE
    writes = len(re.findall(r"\b(?:%s)\s*\(\s*%s\s*[,)]" % ("|".join(sorted(doors)), re.escape(name)), rest))
    # a field of the fill itself (fill.fresh = true, fill.lane in a log line; row_fill.hpp RowFill, a plain struct)
    # hands the fill to no code; a member called as a function still might (B4368, TerrainHubMcroPubSystem)
    writes += len(re.findall(r"\b%s\s*(?:\.|->)\s*[A-Za-z_]\w*\b(?!\s*\()" % re.escape(name), rest))
    captures = sum(1 for found in re.finditer(r"\[([^\[\]]*)\]\s*[({]", rest) for item in found.group(1).split(",")
                   if "".join(item.split()) == "&" + name)
    return uses != writes + captures


def top_arguments(args):
    """The top-level arguments of a call, args being its text from the open to the closing parenthesis."""
    depth, start, found = 0, 1, []
    for index, ch in enumerate(args):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 1:
            found.append(args[start:index].strip())
            start = index + 1
    found.append(args[start:len(args) - 1].strip())
    return found


def hands_registry(args, registry_names):
    """Whether a call hands the registry itself to its callee: one top-level argument is a registry name, bare or
    behind & or * (F2079 step 6a). A registry inside an argument expression, registry.view<T>(),
    registry.storage<T>().size(), hub::row_create(registry, ...) or sdk::row_has(reg, ...), is a call of the tick
    itself, read by the member walk and the call walk where it stands; the callee gets its result, never the registry
    (measured 2026-12-18 08:26: all 22 'defined in another file' reasons of the table of 06:33 had that form)."""
    return any(pattern(r"[&*]?\s*(%s)" % "|".join(re.escape(r) for r in registry_names)).fullmatch(argument)
               for argument in top_arguments(args)) if registry_names else False


def local_lambdas(body):
    """The names a body binds to a lambda of its own (auto name = [...](...) { ... }): their bodies stand in the body
    and are read with it, so a call of such a name hands the registry to no function of another file."""
    return set(re.findall(r"\bauto\s*&{0,2}\s*([A-Za-z_]\w*)\s*=\s*\[", body))


def without_off_lane(body):
    """The body of a row-fill door without its branch off the lane: row_fill_begin hands the fill its value books
    (fill.values) only when its lane is 0 (api.cpp row_fill_begin), so the block under `if (fill.values != nullptr)`
    never runs on a lane, and what it changes is no change of the lane (B4368, row_fill_u32 and set_u32_apply)."""
    found = OFF_LANE_BRANCH.search(body)
    while found is not None:
        opened = body.find("{", found.end() - 1)
        body = body[:found.start()] + body[closing(body, opened, "{", "}"):]
        found = OFF_LANE_BRANCH.search(body)
    # a branch on the lane that returns leaves the rest of the body to the fill off a lane (api.cpp row_fill_retire:
    # its storage changes stand behind `if (fill.lane != 0u) { ... return; }`), so that tail is no change of the lane
    lane = LANE_ONLY_BRANCH.search(body)
    if lane is not None:
        opened = body.find("{", lane.end() - 1)
        end = closing(body, opened, "{", "}")
        if re.search(r"\breturn\s*;\s*\}$", body[opened:end]):
            body = body[:end]
    return body


def closing(text, start, open_ch, close_ch):
    depth = 0
    for index in range(start, len(text)):
        if text[index] == open_ch:
            depth += 1
        elif text[index] == close_ch:
            depth -= 1
            if depth == 0:
                return index + 1
    return len(text)


def angle_args(text, start):
    """The last names of the template arguments of the bracket at start, and the index behind it."""
    depth = 0
    end = -1
    for index in range(start, min(len(text), start + 600)):
        ch = text[index]
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
            if depth == 0:
                end = index
                break
        elif ch in ";{}":
            break
    if end < 0:
        return [], start
    parts, depth, current = [], 0, ""
    for ch in text[start + 1:end]:
        if ch in "<(":
            depth += 1
        elif ch in ">)":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(current)
            current = ""
        else:
            current += ch
    parts.append(current)
    names = []
    for part in parts:
        # an instance of a storage template over a number (ParCell<3u>) is its own storage, named as the run names it
        instance = re.fullmatch(r"\s*(?:const\s+)?(?:[\w:]+::)?([A-Za-z_]\w*)\s*<\s*(\d+)[uUlL]*\s*>\s*", part)
        if instance:
            names.append("%s<%s>" % instance.groups())
            continue
        found = re.findall(r"[A-Za-z_]\w*", re.sub(r"\bconst\b", " ", part))
        if found:
            names.append(found[-1])
    return names, end + 1


PARAMETER_LISTS = {}  # function body → the parameter lists it is defined with, "(...)"
DEFINITION_TAIL = re.compile(r"\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?(?:final\s*)?(?:->\s*[^{;]+)?\{")


def function_bodies(text):
    """Every function the file defines: its last name -> the list of its bodies."""
    bodies = {}
    for found in CALL.finditer(text):
        name = "".join(found.group(1).split()).split("::")[-1]
        if name in KEYWORDS:
            continue
        after = closing(text, found.end() - 1, "(", ")")
        # matched in place at after: slicing the rest of the text per call match was quadratic as well (F2117)
        tail = DEFINITION_TAIL.match(text, after)
        if tail is None:
            continue
        # THE LOOK BACK STAYS BY THE CALL (F2117): the text before the name, white space stripped, is read only
        # where it ends; the whole prefix sliced per call made the walk quadratic in the length of the file.
        start = found.start()
        while start > 0 and text[start - 1].isspace():
            start -= 1
        if text[max(0, start - 6):start].endswith(("=", "(", ",", "return", "&&", "||", "!", "?")):
            continue
        brace = tail.end() - 1
        body = text[brace:closing(text, brace, "{", "}")]
        handed = JOURNAL_PARAM.findall(text[found.end() - 1:after])
        if handed:
            JOURNAL_PARAMETERS.setdefault(body, set()).update(handed)
        bodies.setdefault(name, []).append(body)
        if "(" in body:
            # what a caller hands in at a place carries the name of that parameter inside the body (FreshRows)
            PARAMETER_LISTS.setdefault(body, set()).add(text[found.end() - 1:after])
    return bodies


INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^>"]+)[>"]', re.M)
HEADER_ROOTS = ("foundation", "core", "kernel", "modules", "plugins", "shared")
HEADERS = {}  # "ase/<unit>/..." → the header file under <root>/<unit>/include
FILE_FUNCTIONS = {}  # file → (its function bodies, the names its Registry parameters carry, its includes)
CLOSURES = {}  # file → the project headers it reaches through its includes
SOURCES = {}  # unit folder → its sources by stem
IMPLEMENTED = {}  # header → the sources of its unit that carry its stem
DECLARED = {}  # header → the names it declares with a parameter list (blanked text)
SOURCE_TEXTS = CADENCE.TEXTS  # file → its text, read once, shared with the registration scan (F2124)
BLANKED_TEXTS = {}  # file → its text with comments and literals blanked, blanked once
PATTERNS = {}  # pattern text → its compiled form, compiled once (F2124)


def pattern(text):
    """The compiled form of a pattern built from a name at run time, compiled once per run. The re module keeps 512
    patterns: the names of every body overflowed it, so 33260 patterns were compiled in one run, the fixed ones
    among them again and again (F2124, profile of 2026-12-18 22:39: 1188555 lookups, 7 s in the compiler)."""
    compiled = PATTERNS.get(text)
    if compiled is None:
        compiled = re.compile(text)
        PATTERNS[text] = compiled
    return compiled
LOCK = re.compile(r"\b(?:lock_guard|unique_lock|scoped_lock|shared_lock|atomic|atomic_ref)\b|\.\s*(?:try_)?lock\s*\(")


def header_index():
    """Every project header by the path an include names (ase/<unit>/...), read once."""
    if not HEADERS:
        for top in HEADER_ROOTS:
            for include in sorted((ROOT / top).glob("*/include")):
                for path in include.rglob("*.hpp"):
                    HEADERS.setdefault(path.relative_to(include).as_posix(), path)
    return HEADERS


def source_text(path):
    """A file's text, read once for every reader of the run (F2117, profile of 2026-12-18 20:3x: 115153 reads over
    36917 files, 35945 of them read more than once, 140.5 s of 259.8 s in the read itself)."""
    text = SOURCE_TEXTS.get(path)
    if text is None:
        text = path.read_text(encoding="utf-8", errors="replace")
        SOURCE_TEXTS[path] = text
    return text


def blanked_text(path):
    """A file's text with its comments and literals blanked, blanked once for every reader of the run (F2117: 78146
    blank calls over 36081 texts in the same profile)."""
    text = BLANKED_TEXTS.get(path)
    if text is None:
        text = blank(source_text(path))
        BLANKED_TEXTS[path] = text
    return text


def file_functions(path):
    """The function bodies a file defines, the names of its Registry parameters and the project headers it names."""
    if path not in FILE_FUNCTIONS:
        raw = source_text(path)
        text = blanked_text(path)
        index = header_index()
        named = [index[name] for name in INCLUDE.findall(raw) if name in index]
        FILE_FUNCTIONS[path] = (function_bodies(text), set(REGISTRY_PARAM.findall(text)), named)
    return FILE_FUNCTIONS[path]


def implementations(header):
    """The sources of the unit of a header that carry its stem (include/ase/physics/x/name.hpp, src/x/name.cpp): the
    definitions of what the header only declares. Kept per header (F2117): the closure of every system asks the same
    headers again, and building the unit path per ask cost the generator more than a tenth of its run."""
    found = IMPLEMENTED.get(header)
    if found is None:
        unit = ROOT.joinpath(*header.relative_to(ROOT).parts[:2])
        if unit not in SOURCES:
            stems = {}
            for source in sorted((unit / "src").rglob("*.cpp")) if (unit / "src").is_dir() else []:
                stems.setdefault(source.stem, []).append(source)
            SOURCES[unit] = stems
        found = SOURCES[unit].get(header.stem, [])
        IMPLEMENTED[header] = found
    return found


def include_closure(path):
    """The project files a source reaches through its includes, nearest first, the source itself left out: every
    header and the sources of its unit that implement it."""
    if path not in CLOSURES:
        seen, order, queue = {path}, [], list(file_functions(path)[2])
        while queue:
            header = queue.pop(0)
            if header in seen:
                continue
            seen.add(header)
            order.append(header)
            queue.extend(file_functions(header)[2])
            queue.extend(source for source in implementations(header) if source not in seen)
        CLOSURES[path] = order
    return CLOSURES[path]


class Helpers:
    """The helpers a system reaches in other files (F2079 package 8b): a call that hands the registry to a function
    another file of its include closure defines is judged by that function's body, as a helper of its own file is;
    a callee with no body in the closure stays an alone reason."""

    def __init__(self, path):
        self.files = include_closure(path) if path is not None else []

    def bodies(self, name):
        """Each body of name in the closure, with the names the Registry parameters of its own file carry: a body
        from another file never takes the names of the system's file (a result named r is no registry there). A name
        a header of the closure declares and no file of the closure defines is defined by a source of that header's
        unit under another stem (serial.hpp in serial_api.cpp, replica_topo_serializer.hpp in
        replica_topo_hlth_serializer.cpp; measured 2026-12-18 08:36: all 9 'defined in another file' reasons of the
        table of 08:35 had that form): those sources are read one level, as the closure is."""
        found = []
        for header in self.files:
            functions, names, _ = file_functions(header)
            found.extend((body, frozenset(names)) for body in functions.get(name, []))
        if found:
            return found
        reached = set(self.files)
        for header in self.files:
            if header.suffix != ".hpp" or name not in declared(header):
                continue
            for source in unit_sources(header):
                if source in reached:
                    continue
                reached.add(source)
                functions, names, _ = file_functions(source)
                found.extend((body, frozenset(names)) for body in functions.get(name, []))
        return found


def declared(header):
    """The names a header declares or defines with a parameter list, read from its blanked text."""
    if header not in DECLARED:
        text = blanked_text(header)
        DECLARED[header] =set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", text))
    return DECLARED[header]


def unit_sources(header):
    """Every source of the unit a header belongs to (<root>/<unit>/src/**/*.cpp)."""
    implementations(header)
    unit = ROOT.joinpath(*header.relative_to(ROOT).parts[:2])
    return [source for stem in sorted(SOURCES[unit]) for source in SOURCES[unit][stem]]


def hub_functions():
    """The names of the hub and sdk functions that take the registry, read from their declarations. The row functions
    that take the view of the caller first and the registry behind it (with_row, without_row) are named by hand, or a
    system of ase-hub calling one without its namespace would lose the kind it reads (B4395)."""
    names = set(ROW_STORAGE_READ)
    for folder in HUB_HEADER_DIRS:
        if not folder.is_dir():
            continue
        for path in sorted(folder.rglob("*.hpp")):
            names.update(REGISTRY_DECL.findall(blanked_text(path)))
    return names


def tree_sources(folder, suffixes):
    """The files under a folder with one of the suffixes, tests and build trees left out (a path holding /tests/ or
    /build). A folder whose own path already holds one is never entered: every file under it is left out anyway, and
    the build trees hold far more files than the sources (F2117). A hidden folder (.claude, .git) is never entered
    either: the agent worktrees under modules/*/.claude are other checkouts of the tree, not its source (measured
    2026-12-18 17:31: 90654 C++ files under modules/ase-gis/.claude alone, of 134982 reached under modules)."""
    for top, dirs, files in os.walk(folder):
        dirs[:] = [name for name in dirs
                   if not name.startswith(".")
                   and "/build" not in "%s/%s" % (top, name) and "/tests/" not in "%s/%s/" % (top, name)]
        for name in files:
            path = pathlib.Path(top) / name
            posix = path.as_posix()
            if path.suffix in suffixes and "/tests/" not in posix and "/build" not in posix:
                yield path


def listened_storages():
    """The components a storage listener is connected to anywhere in the tree (tests left out): a write into one runs
    foreign code, so the writing system runs alone. The entity storage stands apart: create and destroy are judged
    on their own."""
    names = set()
    for top in LISTENER_ROOTS:
        folder = ROOT / top
        if not folder.is_dir():
            continue
        for path in tree_sources(folder, (".cpp", ".hpp")):
            # the bytes decide first (F2117): of the files walked, only those that name on_ are decoded
            if path not in SOURCE_TEXTS and b"on_" not in path.read_bytes():
                continue
            text = source_text(path)
            if "on_" not in text:
                continue
            names.update(LISTENER_DECL.findall(blanked_text(path)))
    names.discard("Entity")
    names.discard("Component")
    return names


# F2079 point 4: the definitions of the hub and sdk functions, read to learn which write a lane may run beside another
HUB_DOORS = ("modules/ase-hub/src/hub/api.cpp", "modules/ase-sdk/src/api/sdk_api.cpp")
HUB_INLINE_DOOR = "modules/ase-hub/include/ase/hub/api.hpp"  # the doors a header defines: walks and narrowed views
ENTITY_STORAGE = re.compile(r"\bstorage\s*<\s*(?:ase::)?(?:ecs|entt)::[Ee]ntity\s*>")
REGISTRY_USE = re.compile(r"\b(?:r|registry|reg)\s*\.\s*(?!ctx\b)[a-z_]\w*\s*[(<]")
REGISTRY_NAME = re.compile(r"\b(?:r|registry|reg)\b(?!\s*\.\s*ctx\b)")
LANE_JOURNAL = re.compile(r"\blevel_lane\s*\(")
# the mark storage hub::lanes_prepare lays beside the lane journal (api.cpp): a hub write that waits on a lane for the
# level end names it as a read, so it ticks alone (app.cpp storages_ready) in an App whose journal was never laid
LANE_JOURNAL_MARK = "HUB_LANE_JOURNAL"
# the find of a storage by the id the caller hands it (api.cpp row_untag, row_withdraw, row_count: r.storage(tag_id))
# returns the storage that stands or nullptr and never lays one, so it changes no storage map; the caller names that
# id as its hub key (Access.hub_call), and two lanes of the same key meet there. A find by a literal, an index or no
# id at all stays a registry use: its storage is none the caller names.
STORAGE_FIND = re.compile(r"\b(?:r|registry|reg)\s*\.\s*storage\s*\(\s*[a-z_]\w*\s*\)")
# the find lays no storage, but the pointer it returns changes the one that stands (tag->remove(row)), and the hub
# manager changes its fields through its own members: a door that does either and never asks for the lane changes what
# every other lane reads while the level runs, so its caller meets every hub user until the door keeps the change for
# the level end (row_withdraw, row_untag, remove_field; B4349)
FOUND_CHANGE = re.compile(r"\bauto\s*[*&]\s*(\w+)\s*=\s*(?:r|registry|reg)\s*\.\s*storage\s*\([^;]*;"
                          r"(?=.*?\b\1\s*(?:->|\.)\s*(?:remove|erase|clear|emplace|push|insert)\s*[(<])", re.S)
MANAGER_CHANGE = re.compile(r"\bmgr\s*\.\s*(?:remove|store|open|bind|unbind)_\w+\s*\(")
# what lanes_prepare lays stands before the first pass (HubIniMgrSystem::on_start): a function it calls whose every
# body opens with the find of its context entry and returns it (row_home_book) lays that entry on its first call
# alone, so on a lane it finds what stands
LAID_BEFORE_LANES = "lanes_prepare"
FIND_OR_LAY = re.compile(r"\{\s*if\s*\(\s*(?:const\s+)?auto\s*\*\s*(\w+)\s*=\s*(?:r|registry|reg)\s*\.\s*ctx\s*\(\s*\)"
                         r"\s*\.\s*find\s*<[^<>;]+>\s*\(\s*\)\s*;\s*\1\s*!=\s*nullptr\s*\)\s*return\s*\*\s*\1\s*;")
LANE_KEYED = []
DOOR_BODIES = []
DOOR_ENTITY_READS = []
DOOR_ENTITY_READ = re.compile(r"\b(?:r|registry|reg)\s*\.\s*(?:%s)\s*\(" % "|".join(sorted(ENTITY_READ)))


def door_bodies():
    """Every body of every function the hub doors define, by its name, read once."""
    if DOOR_BODIES:
        return DOOR_BODIES[0]
    bodies = {}
    for door in HUB_DOORS:
        path = ROOT / door
        if path.is_file():
            for name, found in function_bodies(blanked_text(path)).items():
                bodies.setdefault(name, []).extend(found)
    DOOR_BODIES.append(bodies)
    return bodies


# the state file door (state_file.hpp) stands apart from the doors above: a write of it that takes its values from the
# caller forms text and hands it to the file manager, which lets one writer in at a time (hub_file_resource_manager.cpp
# write_state_file, write_mutex). It changes no hub storage, so its caller meets no hub user, only the next writer of a
# state file, named by this one key (B4351)
STATE_FILE_DOOR = "modules/ase-hub/src/hub/state_file.cpp"
STATE_FILE_KEY = "HUB_STATE_FILE"
STATE_FILE_WRITES = []
CONTEXT_CHANGE = re.compile(r"\bctx\s*\(\s*\)\s*\.\s*(?:emplace|insert_or_assign|erase)\b")


def state_file_writes():
    """The writes of the state file door that change no storage of the registry: no body of the name uses the registry
    itself, changes the context or hands the registry to anything but such a function of the same file. Read from the
    definitions; a door that lays read text into rows (lay_row_text) sets hub fields and is none of them."""
    if STATE_FILE_WRITES:
        return STATE_FILE_WRITES[0]
    path = ROOT / STATE_FILE_DOOR
    bodies = function_bodies(blanked_text(path)) if path.is_file() else {}
    safe = {name for name, found in bodies.items()
            if not any(REGISTRY_USE.search(body) or CONTEXT_CHANGE.search(body) for body in found)}
    changed = True
    while changed:
        changed = False
        for name in sorted(safe):
            handed = {"".join(call.group(1).split()).split("::")[-1]
                      for body in bodies[name] for call in CALL.finditer(body)
                      if REGISTRY_NAME.search(body[call.end() - 1:closing(body, call.end() - 1, "(", ")")])}
            if handed - KEYWORDS - safe:
                safe.discard(name)
                changed = True
    STATE_FILE_WRITES.append({name for name in safe if name.startswith("write_")})
    return STATE_FILE_WRITES[0]


LANE_BRANCH = re.compile(r"\bif\s*\(\s*const\s+uint32_t\s+lane\s*=\s*(?:ase::)?ecs::level_lane\s*\(\s*\w+\s*\)\s*;"
                         r"\s*lane\s*!=\s*0u\s*\)\s*\{")
# the questions of ase-ecs about the lane (app.cpp): they read the pass kept in the context and no storage, so an entry
# that carries its place, push_back(HubLaneF32{ecs::level_place(r), ...}), hands the registry to nothing
LANE_ASK = re.compile(r"\becs\s*::\s*level_(?:place|lane|lanes|shared)\s*\(\s*\w+\s*\)")
BRANCH_RETURNS = re.compile(r"(?:^|[;{}])\s*return\b[^;{}]*;\s*$")


def lane_part(body):
    """What a hub door runs on a lane: its body up to the end of its lane branch, where that branch always returns
    (api.cpp set_f32: it files the write in the lane journal and is done). The test of the branch is the lane alone
    and its last statement a return under no condition; every other form (row_adopt runs on behind it, row_withdraw
    returns only with a journal) keeps the whole body."""
    branch = LANE_BRANCH.search(body)
    if branch is None:
        return body
    end = closing(body, branch.end() - 1, "{", "}")
    inner = body[branch.end():end].rstrip()
    inner = inner[:-1] if inner.endswith("}") else inner
    # a branch inside another block decides nothing about what stands behind that block
    outer = body[:branch.start()]
    top = outer.count("{") - outer.count("}") <= (1 if body.lstrip().startswith("{") else 0)
    return body[:end] if top and BRANCH_RETURNS.search(inner) else body


def door_entity_reads():
    """The hub doors that read the entity storage (registry.valid and its kin) in their body or in a door they call:
    their caller reads "<entity>" as if it asked itself, so it meets the creator of its level (level_plan.cpp
    level_conflict), which grows that storage. A member call handed the registry counts as such a read as well, and so
    does a door that hands the entity storage out: hub::without_row (api.hpp, defined inline) joins it into the view of
    the caller, and an EnTT view asks every pool but its leading one with contains at each step (entt view.hpp
    all_of_but), so the walk reads that storage beside a create that grows it (B4395). Only what a door runs on a lane
    counts (lane_part, B4396): off a lane nothing ticks beside it."""
    if DOOR_ENTITY_READS:
        return DOOR_ENTITY_READS[0]
    bodies = {name: [lane_part(body) for body in found] for name, found in door_bodies().items()}
    inline = ROOT / HUB_INLINE_DOOR
    headed = function_bodies(blanked_text(inline)) if inline.is_file() else {}
    reads = {name for held in (bodies, headed) for name, found in held.items()
             if any(DOOR_ENTITY_READ.search(body) or ENTITY_STORAGE.search(body) for body in found)}
    changed = True
    while changed:
        changed = False
        for name in sorted(set(bodies) - reads):
            for body in bodies[name]:
                for call in CALL.finditer(body):
                    callee = "".join(call.group(1).split()).split("::")[-1]
                    if callee in KEYWORDS or callee == name:
                        continue
                    if body[:call.start()].rstrip().endswith((".", "->")):
                        args = body[call.end() - 1:closing(body, call.end() - 1, "(", ")")]
                        joins = bool(REGISTRY_NAME.search(LANE_ASK.sub("", args)))
                    else:
                        joins = callee in reads
                    if joins:
                        reads.add(name)
                        changed = True
                        break
                if name in reads:
                    break
    DOOR_ENTITY_READS.append(reads)
    return reads


def lane_keyed_writes():
    """The hub write functions a lane runs beside a hub writer of other keys: every body of the name either hands its
    storage changes to the lane journal (it asks ecs::level_lane) or touches no storage of the registry and calls only
    such functions. Read from the definitions, the largest set that holds; every other hub write meets every hub
    user (api.cpp set_on_lane)."""
    if LANE_KEYED:
        return LANE_KEYED[0]
    bodies = door_bodies()
    laid = set()
    for body in bodies.get(LAID_BEFORE_LANES, ()):
        for call in CALL.finditer(body):
            callee = "".join(call.group(1).split()).split("::")[-1]
            if callee in bodies and all(FIND_OR_LAY.match(found) for found in bodies[callee]):
                laid.add(callee)
    safe = set(bodies)
    changed = True
    while changed:
        changed = False
        for name in sorted(safe):
            for body in bodies[name]:
                body = without_off_lane(body)
                if LANE_JOURNAL.search(body) or name in laid:
                    continue
                bad = bool(REGISTRY_USE.search(STORAGE_FIND.sub("", body)) or FOUND_CHANGE.search(body)
                           or MANAGER_CHANGE.search(body))
                for call in CALL.finditer(body):
                    if bad:
                        break
                    callee = "".join(call.group(1).split()).split("::")[-1]
                    if callee in KEYWORDS:
                        continue
                    if body[:call.start()].rstrip().endswith((".", "->")):
                        # a member of a manager handed the registry may change any storage of it (release_values)
                        args = body[call.end() - 1:closing(body, call.end() - 1, "(", ")")]
                        bad = bool(REGISTRY_NAME.search(args))
                        continue
                    if callee not in bodies:
                        # a function defined elsewhere that is handed the registry may change any storage of it
                        args = body[call.end() - 1:closing(body, call.end() - 1, "(", ")")]
                        bad = bool(REGISTRY_NAME.search(args))
                        continue
                    bad = callee != name and callee not in safe
                if bad:
                    safe.discard(name)
                    changed = True
                    break
    LANE_KEYED.append(safe)
    return safe


ENTITY_CONSTRUCT = re.compile(r"\bon_construct\s*<\s*(?:ecs::|entt::)?(?:Entity|entity)\s*>\s*\(\s*\)\s*"
                              r"\.\s*connect\s*<\s*&\s*(?:[\w:]+::)?(\w+)\s*>")


def construct_keys():
    """The hub keys the construct listeners of the entity storage write and read, read from their bodies anywhere in
    the tree (tests left out): a create runs them, so a creating system writes those keys. None: a listener body
    names a key by no literal, or the body is not found, so a creating system writes keys its code does not name."""
    writes, reads = set(), set()
    for top in LISTENER_ROOTS:
        folder = ROOT / top
        if not folder.is_dir():
            continue
        for path in tree_sources(folder, (".cpp",)):
            # the bytes decide first: the few files that name a listener are read as text, the others never decoded
            if path not in SOURCE_TEXTS and b"on_construct" not in path.read_bytes():
                continue
            raw = source_text(path)
            if "on_construct" not in raw:
                continue
            text = blanked_text(path)
            for found in ENTITY_CONSTRUCT.finditer(text):
                listener = function_bodies(text).get(found.group(1))
                if not listener:
                    return None
                for body in listener:
                    for call in CALL.finditer(body):
                        parts = "".join(call.group(1).split()).split("::")
                        if not any(space in HUB_NAMESPACES for space in parts[:-1]) or "log" in parts[:-1]:
                            continue
                        args = body[call.end() - 1:closing(body, call.end() - 1, "(", ")")]
                        literals = HASHED.findall(args)
                        if not literals:
                            return None
                        (reads if HUB_READ_VERB.match(parts[-1]) else writes).update(literals)
    return writes, reads


def mutated(body, name, seen=frozenset()):
    """Whether the code changes what name refers to, or hands it on to a call that may. The name lists of structured
    bindings are blanked first: they declare the name and hand it nowhere. seen holds the aliases already followed."""
    seen = seen | {name}
    word = re.escape(name)
    plain = BINDINGS_BLANKED.get(body)
    if plain is None:
        if len(BINDINGS_BLANKED) > 64:
            BINDINGS_BLANKED.clear()
        plain = BINDING_LIST.sub(lambda m: " " * len(m.group(0)), body)
        BINDINGS_BLANKED[body] = plain
    body = plain
    return bool(pattern(r"\b" + word + MUTATION).search(body) or
                pattern(r"(?:\+\+|--)\s*" + word + r"\s*(?:\.|->)").search(body) or
                any(not declared_at(body, found.start())
                    for found in pattern(r"(?<![.:>\w])" + word + r"\s*=(?!=)").finditer(body)) or
                pattern(r"\b" + word + MEMBER_CHAIN + r"\s*(?:\.|->)\s*(?!" + CONST_QUERY + r"\s*\()[a-z_]\w*\s*\(")
                .search(body) or
                pattern(r"[(,]\s*[&*]?\s*" + word + r"\s*[,)]").search(body) or
                pattern(r"[(,]\s*&\s*" + word + MEMBER_CHAIN + r"\s*[,)]").search(body) or
                aliased(body, name, seen))


def aliased(body, name, seen):
    """Whether a reference or pointer the code binds from name, `auto& index = *ledger;`, `auto* p = tape->slot;` or
    `Pool* pool = ref != nullptr ? *ref : nullptr;`, is changed: the declaration of name itself is no write
    (declared_at), so a write through its alias is found through the alias (F2079: CapacityOrchNodeSlncSystem writes
    its ledger through index, ReplicaAthrCmdRecSystem its pool through pool). A const alias reads."""
    found = pattern(r"(?<!const)\s+(?:auto|[\w:]+(?:<[^;{}()]*>)?)\s*[&*]{1,2}\s*([A-Za-z_]\w*)\s*=(?!=)[^;{}]*?"
                    r"(?<![\w.>:])" + re.escape(name) + r"\b[^;{}]*;")
    return any(alias.group(1) not in seen and mutated(body, alias.group(1), seen | {alias.group(1)})
               for alias in found.finditer(body))


def declared_at(body, at):
    """Whether the name at `at` is declared there, `auto* tape = ...` or `Kind& kind = ...`, not assigned: before it
    stands a type word, alone or with * or &. A declaration binds the name and changes nothing (F2079 HUB-0012: every
    context pointer `auto* tape = registry.ctx().find<T>()` read as a write of T). `*tape = v` and `x = tape = v`
    stay assignments: before the * stands no type word."""
    head = body[max(0, at - 80):at].rstrip()
    stripped = head.rstrip("*&").rstrip()
    if stripped is not head and len(stripped) < len(head):
        return bool(re.search(r"[\w>]$", stripped))
    return bool(re.search(r"[\w>]$", head)) and not re.search(r"\b(?:return|else|case)$", head)


class Access:
    def __init__(self):
        self.reads, self.writes, self.ctx_reads, self.ctx_writes = set(), set(), set(), set()
        self.hub, self.creates, self.reasons = "none", False, []
        # a create on the lane itself (registry.create, a hub row create): the entity storage and the hub keys of its
        # construct listeners change beside the level; a create through ecs::journal changes neither on the lane
        self.direct_creates = False
        # the storages a system writes through a call that fires an EnTT signal (emplace, insert, patch, replace,
        # remove, erase, clear, a handed-out storage, a group, a typed handle); a write in place through get, try_get
        # or a view slot changes the value and fires no listener, so only these meet a listened storage (P1105 6c)
        self.signalled = set()
        # F2079 point 4: the hub keys and row kinds a system reads and writes, and whether it reads or writes a key
        # its code does not name (a computed key, a whole row, the value storages of the hub): then it meets every
        # hub writer, or every hub reader and writer
        self.hub_reads, self.hub_writes = set(), set()
        self.hub_read_open, self.hub_write_open = False, False
        self.key_calls, self.hub_open_reasons = [], []
        self.releases = 0  # the hub calls that release a row (ROW_RELEASE); their keys come from release_keys
        self.parameters = {}  # the types each template parameter of the file stands for (template_arguments)
        # F2079 package 8a: the changes kept in the lane journal (journal.hpp): the storages its emplace, remove and
        # erase change at the level end, and the verbs it calls; none of them is a write of the level
        self.journal_writes, self.journal_verbs = set(), set()

    def hub_use(self, kind):
        if kind == "write" or self.hub == "none":
            self.hub = kind

    def hub_call(self, kind, name, args, registry_names):
        """One call into the hub: its hashed literals name its keys; without one, the names it hands are resolved
        once every body is read (resolve_keys). A release hands a row: its keys come from release_keys."""
        if name in ROW_RELEASE:
            self.releases += 1
            return
        literals = HASHED.findall(args)
        if literals:
            (self.hub_writes if kind == "write" else self.hub_reads).update(literals)
            return
        names = {name for name in IDENTIFIER.findall(re.sub(r'"[^"]*"', "", args))} - set(registry_names)
        self.key_calls.append((kind, name, names))

    def resolve_keys(self, handed):
        """The keys of the calls that hand a name: a name whose every binding in the code read is a hashed literal is
        those keys (HandedKeys); a call none of whose names resolves reads or writes a key its code does not name."""
        for kind, name, names in self.key_calls:
            keys = set().union(*(handed.of(n) or () for n in names))
            if keys:
                (self.hub_writes if kind == "write" else self.hub_reads).update(keys)
                continue
            if name in GENERATION_ASK:
                self.reads.add(LANE_JOURNAL_MARK)  # alone in an App whose lane journal, and so whose book, never stood
                continue
            self.open_why("hub::%s hands a key its code does not name" % name)
            if kind == "write":
                self.hub_write_open = True
            else:
                self.hub_read_open = True
        self.release_keys()

    def release_keys(self):
        """The keys of the rows the system releases (F2079 point 4): a release takes the row out of the storage of
        its kind and of its marks and drops its fields, so it writes every one of them. The row is one the code reaches
        by name: a kind or mark it walks, creates or tags, or a kind whose field it reads or writes (hub_rows.json). A
        system whose code names no kind of row releases a row of a kind nobody can name, and meets every hub user."""
        if not self.releases:
            return
        owner, members = row_kinds()
        named = self.hub_reads | self.hub_writes | self.reads | self.writes
        kinds = set()
        for name in named:
            kinds |= owner.get(name, set())
        if not kinds:
            self.open_why("hub::row_release hands a row of a kind its code does not name")
            self.hub_write_open = True
            return
        for kind in kinds:
            self.hub_writes |= members[kind]

    def open_why(self, reason):
        if reason not in self.hub_open_reasons:
            self.hub_open_reasons.append(reason)

    def alone(self, reason):
        if reason not in self.reasons:
            self.reasons.append(reason)


def follow_write(body, at, after, types, writes):
    """A get whose result is changed in place, or bound to a reference, pointer or binding the code changes."""
    tail = body[after:after + 400]
    call = re.match(r"\s*\(", tail)
    if call:
        rest = tail[closing(tail, call.end() - 1, "(", ")"):]
        if re.match(MUTATION, rest) or re.match(r"\s*(?:\.|->)\s*[a-z_]\w*\s*\(", rest):
            writes.update(types)
    head = body[max(0, at - 160):at]
    bound = BOUND.search(head)
    if bound and not bound.group(1) and mutated(body, bound.group(2)):
        writes.update(types)
    tied = re.search(r"(const\s+)?auto\s*&{0,2}\s*\[([^\]]*)\]\s*=\s*[^;=]*$", head)
    if tied and not tied.group(1):
        if any(slot.strip() and mutated(body, slot.strip()) for slot in tied.group(2).split(",")):
            writes.update(types)


def typed_handle(body, kind):
    """Whether the code holds a component by a reference or pointer that is not const: a lambda parameter
    `Kind& k`, a binding `Kind* k = ...`, a member `Kind& k`."""
    for found in pattern(r"(?<![\w])" + re.escape(kind) + r"\s*(?:&(?!&)|\*)").finditer(body):
        before = body[max(0, found.start() - 24):found.start()]
        if re.search(r"\bconst\s+(?:[\w:]+::)?$", before) or re.search(r"<\s*$", before):
            continue
        return True
    return False


def storage_handle(body, at, after, types, access):
    """A storage handed out by registry.storage<T>() at `at`, its template arguments ending at `after`, judged by what
    the code does with it (F2079 6a, P1105 6c): a member of POOL_READ reads T; a member of POOL_IN_PLACE reads T and may
    change a value in place, a write that fires no listener; any other member (emplace, insert, remove, erase, patch,
    clear, sort) writes T and fires its signals. The member is the one chained to the call, or every member called on
    the name the call is bound to (auto& pool = registry.storage<T>()). A handle neither chained nor bound, or a bound
    name used without a member (passed on, kept), stays a signalled write: what it does is unseen. A handle bound as
    const (const auto& pool = registry.storage<T>()) changes nothing through any member and reads T only (B4314: the
    const pools of GisTrrMcroHndSynSystem read with get made it a writer of four request types)."""
    call = re.match(r"\s*\(([^()]*)\)", body[after:after + 200])
    uses = []
    if call is not None:
        tail = after + call.end()
        chained = re.match(r"\s*(?:\.|->)\s*(\w+)", body[tail:tail + 80])
        bound = re.search(r"(\bconst\s+)?\bauto\s*(\bconst\s*)?&{1,2}\s*([A-Za-z_]\w*)\s*=\s*$",
                          body[max(0, at - 160):at])
        if chained:
            uses.append(chained.group(1))
        elif bound and (bound.group(1) or bound.group(2)):
            access.reads.update(types)
            return
        elif bound:
            name = re.escape(bound.group(3))
            for use in re.finditer(r"(?<![\w.>])%s\b(?:\s*(?:\.|->)\s*(\w+))?" % name, body[tail:]):
                uses.append(use.group(1) or "")
    if not uses:
        uses.append("")
    access.reads.update(types)
    for member in uses:
        if member in POOL_READ:
            continue
        access.writes.update(types)
        if member not in POOL_IN_PLACE:
            access.signalled.update(types)


CTX_BEFORE =re.compile(r"\bctx\s*\(\s*\)\s*(?:\.|->)\s*$")
TYPE_ALIAS = re.compile(r"\busing\s+([A-Za-z_]\w*)\s*=\s*(?:typename\s+)?(?:[\w]+::)*([A-Za-z_]\w*)\s*;")
ENTITY_TYPES = {"Entity", "entity"}
# a function template of one type parameter (template <typename Row> const Row* catalog_row(...)): the parameter and
# the name of the function, so a call of the parameter's type stands for the types its call sites hand it
TEMPLATE_FUNCTION = re.compile(
    r"\btemplate\s*<\s*(?:typename|class)\s+([A-Za-z_]\w*)\s*>\s*(?:[\w:<>*&,\s]+?)\b([A-Za-z_]\w*)\s*\(")
# a generic lambda of one auto parameter (const auto pending_of = [&registry](auto tag) {...}) whose body names the
# type of that parameter (using TemplateTag = decltype(tag);): the alias stands for every type a call site hands the
# lambda as a value (pending_of(RenderDataTmplFineTag{})); left unresolved, the alias named a storage no run lays and
# kept RenderDataHubTmplPubSystem alone (register B3131, 2566 us storage not laid in the budget run of 2026-12-22)
GENERIC_LAMBDA = re.compile(r"\b([A-Za-z_]\w*)\s*=\s*\[[^\]]*\]\s*\(\s*auto\s+([A-Za-z_]\w*)\s*\)")
DECLTYPE_ALIAS = r"\busing\s+([A-Za-z_]\w*)\s*=\s*decltype\s*\(\s*{param}\s*\)\s*;"


def template_arguments(text):
    """The types the call sites of a file hand each type parameter of its one-parameter function templates
    (catalog_row<ObservationDatSrcComponent>(...) hands Row the type ObservationDatSrcComponent). Read over the whole
    file: the template head stands outside the body of the function, and its call sites in other bodies. A parameter
    no call site names stays out of the map, so its name stands as it is and keeps its system alone."""
    found = {}
    for template in TEMPLATE_FUNCTION.finditer(text):
        parameter, function = template.group(1), template.group(2)
        call = pattern(r"\b" + re.escape(function) + r"\s*<\s*(?:\w+::)*([A-Za-z_]\w*)\s*>\s*\(")
        types = sorted({site.group(1) for site in call.finditer(text)} - {parameter})
        if types:
            found.setdefault(parameter, set()).update(types)
    # the generic lambdas: the decltype alias of the parameter takes the types handed at the call sites as values; one
    # alias name used by several lambdas of the file stands for the union of their types
    for lambda_head in GENERIC_LAMBDA.finditer(text):
        function, parameter = lambda_head.group(1), lambda_head.group(2)
        call = pattern(r"\b" + re.escape(function) + r"\s*\(\s*(?:\w+::)*([A-Za-z_]\w*)\s*\{\s*\}\s*\)")
        types = sorted({site.group(1) for site in call.finditer(text)})
        alias = re.search(DECLTYPE_ALIAS.format(param=re.escape(parameter)), text[lambda_head.end():])
        if types and alias is not None:
            found.setdefault(alias.group(1), set()).update(types)
    return found


def storage_names(body, names, parameters):
    """The storages the type names of a call stand for, as app.cpp refresh_present names them at run time: an alias
    of the body (using Row = CharacterBufCtlgRowComponent) is its type, a type parameter of a function template of the
    file stands for every type its call sites hand it (parameters, template_arguments of the file; F2079 B3956: the
    parameter name Row named a storage no run lays), and the entity type (ecs::Entity, entt::entity) is the entity
    storage "<entity>". A name the run never lays keeps its system alone for good."""
    aliases = {alias: target for alias, target in TYPE_ALIAS.findall(body)}
    out = []
    for written in names:
        for name in sorted(parameters[written]) if written in parameters else [written]:
            name = aliases.get(name, name)
            if name in ENTITY_TYPES:
                out.append("<entity>")
            elif name[:1].isupper():
                out.append(name)
    return out


def storage(body, access, views):
    for found in re.finditer(r"\b(view|get|try_get|group|exclude|all_of|any_of|none_of)\s*<", body):
        if CTX_BEFORE.search(body[max(0, found.start() - 40):found.start()]):
            continue  # registry.ctx().get<T>(): a context entry (context()), never a storage
        names, after = angle_args(body, found.end() - 1)
        types = storage_names(body, names, access.parameters)
        if not types:
            continue
        if found.group(1) == "group":
            access.writes.update(types)
            access.signalled.update(types)
            continue
        access.reads.update(types)
        if found.group(1) in ("get", "try_get"):
            follow_write(body, found.start(), after, types, access.writes)
        if found.group(1) == "view":
            data = [n for n in types if not n.endswith("Tag") and n != "<entity>"]
            each = re.match(r"\s*\([^;{}]*?\)\s*\.\s*each\s*\(\s*\[[^\]]*\]\s*\(([^)]*)\)", body[after:after + 600])
            if each:
                params = [p.strip() for p in each.group(1).split(",") if p.strip()]
                if len(params) == len(data) + 1:
                    params = params[1:]
                for param, kind in zip(params, data):
                    pname = re.findall(r"[A-Za-z_]\w*", param)
                    if pname and "const" not in param and mutated(body, pname[-1]):
                        access.writes.add(kind)
    for kind in list(access.reads):
        if typed_handle(body, kind):
            # a typed handle may emplace, patch or remove through itself: its writes count as signalled
            access.writes.add(kind)
            access.signalled.add(kind)
    for found in re.finditer(r"(const\s+)?auto\s*&{0,2}\s*\[([^\]]*)\]\s*:\s*([^;{]*?)\.each\s*\(\s*\)", body):
        source = found.group(3)
        inline = re.search(r"\bview\s*<", source)
        names = storage_names(body, angle_args(source, inline.end() - 1)[0], access.parameters) if inline else views.get(
            re.split(r"\.|->", source.strip())[-1].strip(), [])
        data = [n for n in names if n[:1].isupper() and not n.endswith("Tag")]
        slots = [s.strip() for s in found.group(2).split(",")]
        if len(slots) == len(data) + 1:
            slots = slots[1:]
        for slot, kind in zip(slots, data):
            if not found.group(1) and mutated(body, slot):
                access.writes.add(kind)
    for found in re.finditer(r"([A-Za-z_]\w*)\s*\.\s*each\s*\(\s*\[[^\]]*\]\s*\(([^)]*)\)", body):
        data = [n for n in views.get(found.group(1), []) if n[:1].isupper() and not n.endswith("Tag")]
        params = [p.strip() for p in found.group(2).split(",") if p.strip()]
        if len(params) == len(data) + 1:
            params = params[1:]
        for param, kind in zip(params, data):
            pname = re.findall(r"[A-Za-z_]\w*", param)
            if pname and "const" not in param and mutated(body, pname[-1]):
                access.writes.add(kind)


def context(body, access):
    for found in re.finditer(r"ctx\s*\(\s*\)\s*\.\s*(\w+)\s*(<)?", body):
        verb = found.group(1)
        if found.group(2):
            kinds, after = angle_args(body, found.end() - 1)
            kinds = kinds or ["?"]
        else:
            made = re.match(r"\s*\(\s*(?:[\w:]+::)?([A-Z]\w*)\s*[{(]", body[found.end():found.end() + 200])
            kinds = [made.group(1)] if made else ["?"]
            after = found.end()
        before = len(access.ctx_writes)
        if verb in ("emplace", "emplace_as", "insert_or_assign", "erase"):
            access.ctx_writes.update(kinds + ["<map>"])
        else:
            access.ctx_reads.update(kinds + ["<map>"])
            follow_write(body, found.start(), after, kinds, access.ctx_writes)
        # a manager of the hub reached through the context is the hub: it joins the hub's conflict class
        if any(kind.startswith("Hub") for kind in kinds):
            access.hub_use("write" if len(access.ctx_writes) > before else "read")


def hub_storage_types():
    """The component and tag types of ase-hub a call through its doors reaches: the storages that hold the values of
    every hub key. They are read from the code behind the doors (B4394): every source of ase-hub and ase-sdk that is
    neither a system nor the declaration of a type or a system, so api.cpp, the resource managers and the inline
    headers. A type of the module no door touches (the rule and level marks of the threshold systems, the send marks)
    is a component like every other: two systems meet over it only where both name it, and the plan compares that."""
    declared, reached = set(), set()
    for path in tree_sources(ROOT / "modules/ase-hub/include", (".hpp",)):
        declared.update(HUB_TYPE_DECL.findall(source_text(path)))
    for unit in ("modules/ase-hub", "modules/ase-sdk"):
        for path in tree_sources(ROOT / unit, (".hpp", ".cpp")):
            place = path.as_posix()
            if "/components/" in place or "/systems/" in place or path.stem.endswith("_sys"):
                continue
            reached.update(HUB_TYPE_NAME.findall(blanked_text(path)))
    return declared & reached


def journal(body, at, access):
    """The verbs a system calls on ecs::journal(registry) at the call at `at`: chained at the call, or on the name the
    journal is held in (auto j = ecs::journal(registry); j.destroy(e)). Every change waits for the level end, so none
    enters the writes of the level; a create takes a place laid free for the system before the level
    (app.cpp lane_journal_create) and so keeps the system a creator, as registry.create does."""
    # closing() answers the index BEHIND the bracket: the dot of a chained verb stands at `end` itself. Read from one
    # further on, no chained verb was booked, and a chained create left its system no creator
    end = closing(body, body.index("(", at), "(", ")")
    # the held door of a plugin, ase::sdk::journal, is held the same way (sdk_journal.hpp journal, B3988)
    # a name holds the journal only where no verb is chained at the call: Entity lay = ecs::journal(registry).create()
    # holds the entity the create hands back, and read as the journal it hid the create
    chained = re.match(JOURNAL_VERB, body[end:])
    held = None if chained else re.search(
        r"([A-Za-z_]\w*)\s*=\s*(?:ase\s*::\s*)?(?:(?:ecs|sdk)\s*::\s*)?$", body[max(0, at - 120):at])
    if chained:
        journal_booked(body, chained, end, access)
    elif held:
        journal_named(body, held.group(1), access)


def journal_named(body, name, access):
    """Books every verb the body calls on the journal it holds under name."""
    for found in pattern(r"\b" + re.escape(name) + JOURNAL_VERB).finditer(body):
        journal_booked(body, found, 0, access)


def journal_handed(body, access):
    """Books the verbs of a journal the body did not open itself (JOURNAL_PARAM, JOURNAL_CAST, B4380): one its function
    or a lambda in it takes as a parameter, and one it takes from the pointer of a callback, held under a name or
    chained at the cast."""
    names = set(JOURNAL_PARAMETERS.get(body, ())) | set(JOURNAL_PARAM.findall(body))
    for cast in JOURNAL_CAST.finditer(body):
        end = closing(body, cast.end() - 1, "(", ")")
        chained = re.match(JOURNAL_VERB, body[end:])
        if chained:
            journal_booked(body, chained, end, access)
        elif cast.group(1):
            names.add(cast.group(1))
    for name in sorted(names):
        journal_named(body, name, access)


def journal_booked(body, found, offset, access):
    """Books one verb of a journal: found is its match of JOURNAL_VERB in the body from offset on."""
    verb = found.group(1)
    access.journal_verbs.add(verb)
    if verb == "create":
        # the place was laid free for the system before the level and goes live in apply_lane_births after it,
        # on the scheduler's thread with its construct listeners (register B3993): the system stays a creator
        # (its slice of laid places), but writes neither the entity storage nor a listener key on its lane
        access.creates = True
    if found.group(2):
        start = found.end() - 1 + offset
        access.journal_writes.update(storage_names(body, angle_args(body, start)[0], access.parameters))
    elif verb == "emplace":
        # THE TYPE OF AN EMPLACE MAY COME FROM ITS VALUE (register B4215, AC-AVT-KERNEL-0011): journal.emplace(e,
        # value) deduces T from the value, and read only behind angle brackets it entered no write; the access
        # table of 08:34 named no write for RenderDataHubGrndFlatCnstSyncSystem, whose journal.emplace(holder,
        # constants) lays RenderDataInpGrndFlatCnstComponent, so writer and readers shared a level
        written = emplaced_value_type(body, found.end() + offset)
        if written is None:
            access.alone("hands journal.emplace a value whose type the generator cannot read")
        else:
            access.journal_writes.update(storage_names(body, [written], access.parameters))


VALUE_BRACED = re.compile(r"\s*(?:[A-Za-z_]\w*\s*::\s*)*([A-Za-z_]\w*)\s*(?:<[^;(){}]*>\s*)?[{(]")
VALUE_NAME = re.compile(r"\s*([A-Za-z_]\w*)\s*$")


def emplaced_value_type(body, opened):
    """The last name of the type of the value journal.emplace(entity, value) is handed at the bracket at `opened`:
    a value built in place (Type{...}, Type(...)) names it, a local or parameter names it at its declaration before
    the call (Type name{...}, const Type& name, Type name = ...). None when neither stands, so the caller keeps the
    system alone rather than dropping the write."""
    if opened >= len(body) or body[opened] != "(":
        return None
    # closing() answers the index behind the closing bracket; the value ends before it
    close = closing(body, opened, "(", ")")
    inner = body[opened + 1:close - 1]
    depth = 0
    comma = -1
    for index, char in enumerate(inner):
        # angle brackets are no depth: the arrow of it->second and a comparison would close one never opened
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
        elif char == "," and depth == 0:
            comma = index
            break
    if comma < 0:
        return None
    value = inner[comma + 1:]
    built = VALUE_BRACED.match(value)
    if built and built.group(1) not in NOT_A_TYPE:
        return built.group(1)
    named = VALUE_NAME.match(value)
    if not named:
        return None
    declared = None
    before = body[:opened]
    for found in pattern(r"(?<![\w.>:])(?:[A-Za-z_]\w*\s*::\s*)*([A-Za-z_]\w*)\s*(?:<[^;(){}]*>\s*)?(?:const\s*)?"
                         r"[&*]{0,2}\s*\b" + re.escape(named.group(1)) +
                         r"\s*(?:=(?!=)|\{|;|,|\))").finditer(before):
        if found.group(1) == "auto":
            # auto name = Type{...}: the type stands in the value it is initialised with
            built = VALUE_BRACED.match(before[found.end():])
            if built and built.group(1) not in NOT_A_TYPE:
                declared = built.group(1)
        elif found.group(1) not in NOT_A_TYPE:
            declared = found.group(1)
    return declared


NOT_A_TYPE =KEYWORDS | {"return", "else", "case", "delete", "new", "throw", "goto", "co_return", "co_yield", "and",
                         "or", "not"}
REGISTRY_MEMBERS = STORAGE_READ | STORAGE_WRITE | ENTITY_READ | LISTENER | {"create", "destroy"}
STRUCTURED = re.compile(r"\bauto\s*(?:const\s*)?[&*]{0,2}\s*\[([^\]]*)\]")


def component_names(body, registry_names):
    """The registry names a body binds to another type: a local, a parameter of a lambda or a structured binding.

    F2079 step 6(a): the names r, reg and registry count as the registry in every function of a file, and a tick that
    binds reg to a component (const auto* reg = registry.try_get<GisRegLyrTypComponent>(...)) made every field of
    that component a registry call whose access is not classified, so the system ran alone. A name stays the registry
    where the body declares it as one or calls a registry member on it, so a write through it is never dropped."""
    bound = set()
    for found in STRUCTURED.finditer(body):
        bound.update(part.strip().lstrip("&*").strip() for part in found.group(1).split(","))
    for name in registry_names:
        # the pattern needs the name literally; a body without it binds nothing, and trying every identifier of
        # the body against it cost the generator seconds (F2117)
        if name not in body:
            continue
        declared = pattern(r"(?<![\w.>:])([A-Za-z_][\w:]*(?:\s*<[^;(){}]*>)?)\s*(?:const\s*)?[&*]{0,2}\s*\b" +
                           re.escape(name) + r"\s*(?:=(?!=)|\{|;|,|\)|:(?!:))")
        for found in declared.finditer(body):
            kind = found.group(1)
            if kind.split("<")[0].strip() not in NOT_A_TYPE and "egistry" not in kind:
                bound.add(name)
    member = r"\s*(?:\.|->)\s*(?:%s)\b" % "|".join(sorted(REGISTRY_MEMBERS))
    return {name for name in bound & set(registry_names) if not pattern(r"\b" + re.escape(name) + member).search(body)}


LAMBDA = re.compile(r"\bauto\s*&{0,2}\s*([A-Za-z_]\w*)\s*=\s*\[")
VALUE_CAST = re.compile(r"\bstatic_cast\s*<[^<>;]*>")
ASSIGNMENT = re.compile(r"([A-Za-z_][\w.]*)\s*(?<![=!<>+\-*/|&^%])=(?!=)([^;]*)")
# the hub functions that ask or change the kind or a mark of a row on the caller's lane (api.cpp); row_tag, row_untag
# and row_withdraw keep their change for the level end, in the order of the calls, so a row laid in this tick meets them
# there (B4349)
ROW_DOORS = {"row_adopt", "row_has"}
HANDLE_OF = {"view", "storage", "group"}


def lambda_bodies(body):
    """The lambdas a body binds to a name: name -> [(parameter list, body)]."""
    lambdas = {}
    for found in LAMBDA.finditer(body):
        after = closing(body, found.end() - 1, "[", "]")
        opened = re.compile(r"\s*\(").match(body, after)
        end = closing(body, opened.end() - 1, "(", ")") if opened else after
        brace = body.find("{", end)
        if brace >= 0:
            lambdas.setdefault(found.group(1), []).append(
                (body[opened.end() - 1:end] if opened else "()", body[brace:closing(body, brace, "{", "}")]))
    return lambdas


def plain_values(expression):
    """The values an expression can hand on unchanged: the expression or the arms of a conditional, casts taken off."""
    return {part.strip().strip("()&* \n\t") for part in re.split(r"\?|(?<!:):(?!:)", VALUE_CAST.sub("", expression))}


KEY_LIST = re.compile(r'\b([A-Za-z_]\w*)\s*(?:\[[^\[\]]*\])?\s*=?\s*\{\s*\{?((?:\s*"[^"\\]+"_hs\s*,?)+)\s*\}?\s*\}')
KEY_LITERAL = re.compile(r'"([^"\\]+)"_hs(?:\.value\(\))?')
KEY_ELEMENT = re.compile(r"([A-Za-z_]\w*)\s*(?:\[[^\[\]]*\])?")


class HandedKeys:
    """The hub keys a name of the code read stands for (B4393). A system that hands "X"_hs to its own reader function
    or lambda, or takes the key out of a fixed list of literals, names X in its code: the name resolves to the literals.

    FAIL CLOSED: the name resolves only where EVERY binding of it in the code read is a literal key, a list of literal
    keys, or a parameter every call hands such a key. A binding of another form (a field of a component, a counter, a
    structured binding, a write through its address), a callable that is passed on instead of called, or a call with
    another value leaves the name unresolved, and its hub call stays open."""

    def __init__(self, called):
        self.called = called  # body read → the name it is called by
        self.lambdas = {}  # body read → [(name, start of the name, start of its parameter list, that list)]
        for body in called:
            found_here = self.lambdas.setdefault(body, [])
            for found in LAMBDA.finditer(body):
                opened = pattern(r"\s*\(").match(body, closing(body, found.end() - 1, "[", "]"))
                if opened is not None:
                    start = opened.end() - 1
                    found_here.append((found.group(1), found.start(1), start,
                                       body[start:closing(body, start, "(", ")")]))
        self.known, self.active = {}, set()

    def of(self, name):
        """The keys name stands for, or None."""
        if name in self.known:
            return self.known[name]
        if name in self.active:
            return None  # a function that hands its own parameter on: the calls from outside decide, none here does
        self.active.add(name)
        self.known[name] = self.resolve(name)
        self.active.discard(name)
        return self.known[name]

    def resolve(self, name):
        word = re.escape(name)
        bound = pattern(r"(?:[\w>&*][ \t\n]*[ \t\n&*][ \t\n]*)(" + word + r")\b\s*(?=[=:;,){\[])"
                        r"|(?<![\w.>])(" + word + r")\s*=(?!=)|[^&]&\s*(" + word + r")\b"
                        r"|\bauto\s*&{0,2}\s*\[[^\]]*\b(" + word + r")\b[^\]]*\]")
        keys = set()
        for body, caller in self.called.items():
            accepted = {}
            for found in pattern(r"\b" + word + r"\s*=(?!=)\s*([^;{}]*);").finditer(body):
                accepted[found.start()] = self.value(found.group(1))
            for found in KEY_LIST.finditer(body):
                if found.group(1) == name:
                    accepted[found.start(1)] = set(HASHED.findall(found.group(2)))
            for callable_name, at, start, parameters in self.lambdas[body]:
                for found in pattern(r"\b" + word + r"\b").finditer(parameters):
                    accepted[start + found.start()] = self.handed(callable_name, name, parameters, {body: at})
            for found in bound.finditer(body):
                at = next(found.start(group) for group in range(1, 5) if found.group(group))
                if pattern(r"\b(?:return|case|else)\s*$").search(body[max(0, at - 12):at]):
                    continue
                if accepted.get(at) is None:
                    return None
            for given in accepted.values():
                if given is None:
                    return None
                keys |= given
            for parameters in PARAMETER_LISTS.get(body, ()):
                if pattern(r"\b" + word + r"\b").search(parameters):
                    given = self.handed(caller, name, parameters, dict.fromkeys(self.called, -1))
                    if given is None:
                        return None
                    keys |= given
        return keys or None

    def handed(self, callable_name, name, parameters, places):
        """The keys every call of callable_name hands at the place of its parameter name; places: the bodies that can
        call it, each with the place its own definition names it at. None: one call hands another value, or the
        callable is passed on, or nothing calls it."""
        listed = [re.findall(r"[A-Za-z_]\w*", one.split("=")[0]) for one in top_arguments(parameters)]
        index = next((place for place, words in enumerate(listed) if words and words[-1] == name), None)
        if index is None or "=" in top_arguments(parameters)[index]:
            return None
        keys = set()
        for body, own in places.items():
            for found in pattern(r"\b" + re.escape(callable_name) + r"\b(\s*\()?").finditer(body):
                if found.start() == own:
                    continue
                if found.group(1) is None:
                    return None
                args = top_arguments(body[found.end() - 1:closing(body, found.end() - 1, "(", ")")])
                given = self.value(args[index]) if index < len(args) else None
                if given is None:
                    return None
                keys |= given
        return keys or None

    def value(self, expression):
        """The keys one handed value names: a literal, a choice between two, an element of a list or a name."""
        text = VALUE_CAST.sub("", expression).strip()
        while text.startswith("(") and closing(text, 0, "(", ")") == len(text):
            text = text[1:-1].strip()
        literal = KEY_LITERAL.fullmatch(text)
        if literal is not None:
            return {literal.group(1)}
        choice = pattern(r'[^?]*\?\s*"([^"\\]+)"_hs\s*:\s*"([^"\\]+)"_hs').fullmatch(text)
        if choice is not None:
            return set(choice.groups())
        element = KEY_ELEMENT.fullmatch(text)
        return self.of(element.group(1)) if element is not None else None


def statement_begin(body, at):
    """Where the statement holding `at` begins. A braced value inside it, ecs::Entity{entt::null}, is part of it: its
    closing brace is followed by the rest of an expression, the one of a block by the next statement."""
    index = at - 1
    while index >= 0:
        if body[index] in ";{":
            return index + 1
        if body[index] == "}":
            if body[index + 1:at].lstrip()[:1] not in tuple(":,);?"):
                return index + 1
            depth = 0
            while index >= 0:
                depth += {"}": 1, "{": -1}.get(body[index], 0)
                if depth == 0:
                    break
                index -= 1
        index -= 1
    return 0


class FreshRows:
    """The hub rows a tick lays, and whether it touches one of them past the lane journal in the same tick.

    A row born through the lane journal goes live at the level end (F2079 4.3, B4330). A hub write or a mark on it waits
    in the journal as well; a registry call on it, a member of a storage handle and a row door of the hub do not: they
    would meet an entity that does not live yet. A system with such a place ticks alone, off a lane, where the hub lays
    the row at once (api.cpp row_create, app.cpp tick_alone). A row is followed through casts and conditionals, through
    a list it is put into, out of a lambda or function that returns it, and into one it is handed to."""

    def __init__(self, bodies, helpers):
        self.bodies, self.helpers = bodies, helpers
        self.makers, self.active = {}, set()

    def definitions(self, name, lambdas, registry_names):
        """The definitions a call of name reaches: [(parameter list, body, the registry names of its file)]."""
        if name in lambdas:
            return [(parameters, body, registry_names) for parameters, body in lambdas[name]]
        found = [(body, registry_names) for body in self.bodies.get(name, [])] or self.helpers.bodies(name)
        return [(parameters, body, names) for body, names in found for parameters in PARAMETER_LISTS.get(body, ())]

    def lays(self, parts, lambdas, registry_names, handed):
        """Whether a call returns a row laid in this tick: a row create of the hub, or a function that returns one."""
        name = parts[-1]
        if name in ROW_CREATE:
            return name not in ROW_CREATE_BATCH and any(space in HUB_NAMESPACES for space in parts[:-1])
        if name in KEYWORDS or any(space in QUIET_NAMESPACES + HUB_NAMESPACES for space in parts[:-1]):
            return False
        if name not in lambdas and name not in self.bodies and not handed:
            return False
        definitions = self.definitions(name, lambdas, registry_names)
        key = (name, tuple(body for _, body, _ in definitions))
        if key not in self.makers:
            self.makers[key] = False  # a function that calls itself asks its own answer once
            self.makers[key] = any(self.returns_row(body, names) for _, body, names in definitions
                                   if "row_create" in body or any(maker in body for maker in self.local_makers()))
        return self.makers[key]

    def local_makers(self):
        return [name for name, bodies in self.bodies.items() if any("row_create" in body for body in bodies)]

    def returns_row(self, body, registry_names):
        lambdas = lambda_bodies(body)
        fresh = {name for name, _ in self.rows(body, registry_names)}
        for found in re.finditer(r"\breturn\b([^;]*);", body):
            if plain_values(found.group(1)) & fresh:
                return True
            if any(self.lays("".join(call.group(1).split()).split("::"), lambdas, registry_names, False)
                   for call in CALL.finditer(found.group(1))):
                return True
        return False

    def scope(self, body, at, declared):
        """The text a name laid at `at` reaches: the rest of its block, or of the body for a name declared before."""
        depth = 0
        for index in range(at, len(body) if declared else at):
            depth += {"{": 1, "}": -1}.get(body[index], 0)
            if depth < 0:
                return body[at:index]
        return body[at:]

    def rows(self, body, registry_names):
        """The names a body gives rows it lays, each with the text it reaches."""
        lambdas, found = lambda_bodies(body), []
        for call in CALL.finditer(body):
            parts = "".join(call.group(1).split()).split("::")
            args = body[call.end() - 1:closing(body, call.end() - 1, "(", ")")]
            end = call.end() - 1 + len(args)
            if parts[-1] in ROW_CREATE_BATCH and any(space in HUB_NAMESPACES for space in parts[:-1]):
                handed = top_arguments(args)
                if len(handed) > 4 and re.fullmatch(r"[\w.]+", handed[4]):
                    found.append((handed[4], body[end:]))
                continue
            if not self.lays(parts, lambdas, registry_names, hands_registry(args, registry_names)):
                continue
            begin = statement_begin(body, call.start())
            before = body[begin:call.start()]
            taken = ASSIGNMENT.search(before)
            if taken is not None:
                lead = before[:taken.start()].rstrip()
                declared = bool(lead) and lead[-1] not in ")" and "." not in taken.group(1)
                found.append((taken.group(1), self.scope(body, end, declared)))
                continue
            braced = re.search(r"[\w:>]\s+([A-Za-z_]\w*)\s*\{$", body[max(0, begin - 160):begin])
            if braced is not None and not VALUE_CAST.sub("", before).strip("( \n\t"):
                found.append((braced.group(1), self.scope(body, closing(body, begin - 1, "{", "}"), True)))
        return self.followed(found)

    def followed(self, found):
        """The rows and every other name of the same text that holds one of them."""
        seen, queue = set(), list(found)
        while queue:
            name, text = queue.pop()
            if (name, len(text)) in seen:
                continue
            seen.add((name, len(text)))
            found.append((name, text))
            for taken in ASSIGNMENT.finditer(text):
                if taken.group(1) != name and name in plain_values(taken.group(2)):
                    queue.append((taken.group(1), text[taken.end():]))
            word = re.escape(name)
            for taken in pattern(r"([A-Za-z_][\w.]*)\s*\.\s*(?:push_back|emplace_back|insert)\s*\(\s*(?:static_cast"
                                 r"\s*<[^<>;]*>\s*\(\s*)?" + word + r"\b").finditer(text):
                queue.append((taken.group(1), text[taken.end():]))
            for taken in pattern(r"\bfor\s*\([^;()]*?[\s&*]([A-Za-z_]\w*)\s*:(?!:)\s*" + word +
                                 r"\s*\)").finditer(text):
                queue.append((taken.group(1), text[taken.end():]))
        return found

    def touched(self, body, registry_names, rows=None):
        """The first place a body touches a row it laid (or one of `rows`) past the journal, or None."""
        lambdas = lambda_bodies(body)
        handles, typed = set(), set()
        for found in re.finditer(r"([A-Za-z_]\w*)\s*=\s*&?\s*([A-Za-z_]\w*)\s*(?:\.|->)\s*(?:view|storage|group)\b\s*(<)?",
                                 body):
            if found.group(2) in registry_names:
                handles.add(found.group(1))
                # WHETHER A COMPONENT STANDS ON THE FRESH ROW IS ANSWERED RIGHT (sparse_set::contains asks its own
                # sparse page, never the entity storage): no, it was laid in this tick. The void storage of a kind or
                # a mark of the hub answers no as well, and there the row was filed under it: it stays a touch
                if found.group(3) and "void" not in angle_args(body, found.end() - 1)[0]:
                    typed.add(found.group(1))
        for name, text in self.rows(body, registry_names) if rows is None else self.followed(rows):
            holds = pattern(r"(?<![\w.>])" + re.escape(name) + r"\b")
            if holds.search(text) is None:
                continue
            for found in re.finditer(r"\b([A-Za-z_]\w*)\s*(?:\.|->)\s*(\w+)\s*(<)?", text):
                if found.group(1) not in registry_names and found.group(1) not in handles:
                    continue
                member, at = found.group(2), found.end()
                # a get of a component the fresh row does not carry fails off a lane as well, so it stands behind its
                # contains, or behind a direct emplace, which is the touch this walk names
                if member in ("contains", "get") and found.group(1) in typed:
                    continue
                at = angle_args(text, at - 1)[1] if found.group(3) else at
                opened = re.compile(r"\s*\(").match(text, at)
                if opened is None:
                    continue
                end = closing(text, opened.end() - 1, "(", ")")
                if holds.search(top_arguments(text[opened.end() - 1:end])[0]):
                    return "registry.%s" % member if found.group(1) in registry_names else "a handle's %s" % member
                chained = re.compile(r"\s*(?:\.|->)\s*(\w+)\s*(?:<[^;(){}]*>)?\s*\(").match(text, end)
                if member in HANDLE_OF and chained is not None and holds.search(
                        top_arguments(text[chained.end() - 1:closing(text, chained.end() - 1, "(", ")")])[0]):
                    return "registry.%s().%s" % (member, chained.group(1))
            for call in CALL.finditer(text):
                parts = "".join(call.group(1).split()).split("::")
                if parts[-1] in KEYWORDS or text[max(0, call.start() - 2):call.start()].endswith((".", "->")):
                    continue
                handed = top_arguments(text[call.end() - 1:closing(text, call.end() - 1, "(", ")")])
                places = [index for index, value in enumerate(handed) if name in plain_values(value)]
                if not places:
                    continue
                if any(space in HUB_NAMESPACES for space in parts[:-1]):
                    if parts[-1] in ROW_DOORS:
                        return "hub::%s" % parts[-1]
                    if parts[-1] != PASS_STATE_CALL:
                        continue
                if parts[-1] == PASS_STATE_CALL:
                    return "the new state of a kept type"
                if any(space in QUIET_NAMESPACES for space in parts[:-1]):
                    continue
                for parameters, inner, names in self.definitions(parts[-1], lambdas, registry_names):
                    listed = top_arguments(parameters)
                    for index in places:
                        words = re.findall(r"[A-Za-z_]\w*", listed[index].split("=")[0]) if index < len(listed) else []
                        key = (inner, index)
                        if not words or key in self.active:
                            continue
                        self.active.add(key)
                        place = self.touched(inner, names, [(words[-1], inner)])
                        self.active.discard(key)
                        if place is not None:
                            return "%s in %s" % (place, parts[-1])
        return None


def analyse(tick_body, bodies, registry_names, hub_names, listened, hub_types, construct, parameters, helpers):
    access = Access()
    access.parameters = parameters
    fresh_rows = FreshRows(bodies, helpers)
    outer = frozenset(registry_names)
    seen, queue, views = set(), [(tick_body, outer)], {}
    called = {tick_body: "tick"}  # body read → the name it is called by (HandedKeys)
    while queue:
        body, registry_names = queue.pop()
        if body in seen:
            continue
        seen.add(body)
        registry_names = frozenset(registry_names) - component_names(body, registry_names)
        if re.search(r"\b(static|thread_local)\s+(?!_cast|_assert)", body):
            access.alone("keeps a static or thread_local")
        if LOCK.search(body):
            # state behind a lock or an atomic is shared past the components: the access table cannot see what it
            # couples (ARCH_ASE_SCHEDULE 6.1a rules 1 and 2, journal_ratchet_guard on managers)
            access.alone("takes a lock or an atomic, shared state no storage shows")
        for found in re.finditer(r"\b(?:auto|[\w:]+)\s+([A-Za-z_]\w*)\s*=\s*\w+\s*(?:\.|->)\s*view\s*<", body):
            views[found.group(1)] = storage_names(body, angle_args(body, found.end() - 1)[0], access.parameters)
        storage(body, access, views)
        context(body, access)
        journal_handed(body, access)
        place = fresh_rows.touched(body, registry_names)
        if place is not None:
            # the row goes live at the level end only: off a lane, in a tick of its own, it lives at once (B4330)
            access.alone("touches a hub row it laid in this tick through %s" % place)
        for found in re.finditer(r"\b([A-Za-z_]\w*)\s*(?:\.|->)\s*(\w+)\s*(<)?", body):
            if found.group(1) not in registry_names:
                continue
            member = found.group(2)
            types = storage_names(body, angle_args(body, found.end() - 1)[0], access.parameters) if found.group(3) else []
            if member in STORAGE_WRITE:
                # a write into a component storage touches that storage only: EnTT 3.13 registry::emplace, remove,
                # erase and patch go to assure<Type>() and never call valid(), so the entity storage stays unread;
                # a clear without types empties every storage and the entities with them
                access.writes.update(types)
                if member not in STORAGE_QUIET:
                    access.signalled.update(types)
                if member == "clear" and not types:
                    access.writes.add("<entity>")
            elif member == "storage":
                # the storage itself is handed out: the members the code calls on it decide (storage_handle)
                after = angle_args(body, found.end() - 1)[1] if found.group(3) else found.end()
                storage_handle(body, found.start(), after, types, access)
            elif member in STORAGE_READ:
                access.reads.update(types)
            elif member == "create":
                access.creates = True
                access.direct_creates = True
                access.writes.add("<entity>")
            elif member == "destroy":
                access.alone("destroys entities: the destroy listeners of the entity storage write the hub")
            elif member in LISTENER:
                access.alone("connects storage listeners in its tick")
            elif member in ENTITY_READ:
                access.reads.add("<entity>")
            else:
                access.alone("calls registry.%s, whose access is not classified" % member)
        lambdas = local_lambdas(body)
        for found in CALL.finditer(body):
            parts = "".join(found.group(1).split()).split("::")
            name = parts[-1]
            if name in KEYWORDS:
                continue
            if len(parts) == 1 and name in lambdas:
                continue  # a lambda of this body: its own text is read with the body
            args = body[found.end() - 1:closing(body, found.end() - 1, "(", ")")]
            hands = hands_registry(args, registry_names)
            preceded = body[max(0, found.start() - 2):found.start()]
            if (preceded.endswith(".") or preceded.endswith("->")) and not hands:
                continue
            receiver = re.search(r"([A-Za-z_]\w*)\s*(?:\.|->)\s*$", body[max(0, found.start() - 80):found.start()])
            if receiver is not None and receiver.group(1) in registry_names:
                # F2079 step 6(a): a member of the registry itself, registry.emplace<T>(registry.create()) or
                # registry.sort<T>([&registry](...)), is judged by the member walk above; the registry in its arguments
                # hands it to no function of another file
                continue
            spaces = parts[:-1]
            if "log" in spaces:
                continue  # sdk::log and hub::log write the log, never a hub key
            if not spaces and name in bodies:
                queue.extend((b, outer) for b in bodies[name] if b not in seen)
                called.update((b, name) for b in bodies[name])
                continue
            sdk_journal = name in (JOURNAL_CALL, PASS_STATE_CALL) and set(spaces) <= {"ase", "sdk"} and "sdk" in spaces
            # the plugin door sdk::journal(registry) is no hub call: it goes to the journal branch below (B3988); nor
            # is sdk::next<T>(registry, e), the new state of the door (sdk_journal.hpp next, B4313)
            # A hub or sdk function that takes no registry (hub_functions reads none in its declaration) and is handed
            # none reaches no storage of the world: hub::rows_ascending orders the caller's list, hub::addr_half_hi
            # splits a number. Filed as a keyless write, it made its caller meet every hub user (D3196,
            # HubHostValRlsSystem); a context entry it is handed is read by the member walk where the caller takes it.
            # A field write of the row fill reaches the world through the fill it is handed (ROW_FILL_WRITE, B4321).
            reaches_world = hands or name in hub_names or name in ROW_FILL_WRITE or name in ROW_FILL_MARK
            if not sdk_journal and ((reaches_world and any(space in HUB_NAMESPACES for space in spaces))
                                    or (hands and not spaces and name in hub_names)):
                if name in state_file_writes():
                    # the values come from the caller and go to the disk: the one thing it shares is the state file
                    access.hub_use("write")
                    access.hub_writes.add(STATE_FILE_KEY)
                    continue
                # every call into the hub or the sdk that reaches the registry is a hub access
                kind ="read" if HUB_READ_VERB.match(name) else "write"
                access.hub_use(kind)
                if name not in ROW_FILL_BEGIN:
                    access.hub_call(kind, name, args, registry_names)
                elif fill_escapes(body, found.start(), found.end() - 1 + len(args)):
                    access.hub_write_open = True
                    access.open_why("hands its hub::%s to code whose fields it does not name" % name)
                if kind == "write" and name not in lane_keyed_writes():
                    access.hub_write_open = True
                    access.open_why("hub::%s changes hub storages on its lane" % name)
                elif kind == "write":
                    # its write waits in the lane journal: without the journal laid it ticks alone
                    access.reads.add(LANE_JOURNAL_MARK)
                if name in ROW_STORAGE_READ or name in ROW_STORAGE_WRITE or name in ROW_STORAGE_KEPT:
                    row_storage(name, args, access)
                if name in door_entity_reads():
                    # the door asks the entity storage (row_adopt: r.valid) on the caller's lane
                    access.reads.add("<entity>")
                if name in ROW_CREATE:
                    # A ROW CREATE OF THE HUB IS A JOURNAL CREATE (B4338, B4339): on a lane api.cpp row_create and
                    # row_create_n take a place laid free for the system (app.cpp lane_journal_create), and the level
                    # end makes it live and lays its kind; the system stays a creator and writes no entity storage
                    access.creates = True
                continue
            if not hands:
                continue
            if any(space in QUIET_NAMESPACES for space in spaces):
                continue
            elif (name == JOURNAL_CALL and (set(spaces) <= {"ase", "ecs"} or set(spaces) <= {"ase", "sdk"})) or (
                    name == JOURNAL_BULK_CALL and set(spaces) <= {"ase", "ecs"}):
                # sdk::journal(registry) is the plugin door over ecs::Journal with the same verbs (sdk_journal.hpp
                # journal, Journal::create, destroy, emplace, remove, erase, clear): read like ecs::journal (B3988)
                # ecs::journal(registry): every change through it waits in the lane journal and is applied after the
                # level with its listeners (journal.hpp, app.cpp apply_lane_births, apply_lane_journal): no alone
                # reason (F2079 package 8a, ARCH_ASE_SCHEDULE 6.1a rule 3). Its creates take places laid free for the
                # system before the level, so a journal creator stays a creator of its level (level_plan.cpp)
                journal(body, found.start(), access)
                continue
            elif name == PASS_STATE_CALL and (set(spaces) <= {"ase", "ecs"} or set(spaces) <= {"ase", "sdk"}):
                # ecs::next<T>(registry, e): the owner writes the new state of T, laid into T after the run of the
                # schedule (pass_state.hpp, app.cpp settle_pass_states); it reads T and writes T@next, so every reader
                # of T stands in its level and reads the state the run began with (ARCH_ASE_SCHEDULE 6.1a rule 2)
                bracket = body.find("<", found.start(), found.end())
                kinds = storage_names(body, angle_args(body, bracket)[0], access.parameters) if bracket >= 0 else []
                if not kinds:
                    access.alone("writes a new state through ecs::next without a type the generator reads")
                access.reads.update(kinds)
                access.writes.update(kind + PASS_STATE_MARK for kind in kinds)
                continue
            elif name.startswith("destroy"):
                access.alone("destroys entities through %s" % "::".join(parts))
            elif helpers.bodies(name):
                # the helper's own body, from the header of the include closure that defines it, is judged as the
                # tick: its storages, ctx, hub calls and further helpers enter the access of the system
                queue.extend((b, names) for b, names in helpers.bodies(name) if b not in seen)
                called.update((b, name) for b, _ in helpers.bodies(name))
            else:
                access.alone("hands the registry to %s, defined in another file" % "::".join(parts))
    for kind in sorted(access.signalled & listened):
        access.alone("writes %s, whose storage runs listeners" % kind)
    if access.direct_creates:
        # a create on the lane runs the construct listeners of the entity storage there: their hub keys are the
        # creator's (a journal create runs them after the level, apply_lane_births)
        access.hub_use("write")
        if construct is None:
            access.hub_write_open = True
            access.open_why("creates entities, whose construct listeners write hub keys no literal names")
        else:
            access.hub_writes.update(construct[0])
            access.hub_reads.update(construct[1])
    access.resolve_keys(HandedKeys(called))
    # A ROW KIND TAKEN AS A STORAGE IS A HUB READ AS WELL (B4368): registry.storage("X"_hs) names no hub call, and a
    # creator of X no longer writes that storage on the level, so without the key the two would share a level and the
    # reader would miss the rows its own schedule laid before it. A direct change (clear) reads what stands there too
    taken = {name for name in access.reads | access.writes if name in row_kinds()[0]}
    if taken - access.hub_reads:
        access.hub_use("read")
        access.hub_reads |= taken
    # a storage of the hub itself, read or written past the api, holds the values of every key
    if access.writes & hub_types:
        access.hub_write_open = True
        access.open_why("writes a hub storage past the api")
    if access.reads & hub_types:
        access.hub_read_open = True
        access.open_why("reads a hub storage past the api")
    return access


def unit_texts(folder):
    return {path: blanked_text(path)
            for path in CADENCE.source_files(folder) if path.suffix in CADENCE.SOURCE_SUFFIXES}


CLASS_NAME = re.compile(r"\b(?:class|struct)\s+([A-Za-z_]\w*)")
CLASS_TAIL = re.compile(r"[^;{(]*\{")
TICK_FILES = {}  # file → (its text, the ends of its Class::tick( by class, the end of its first class head by class,
#                  its facts once read)


def tick_index(path, text):
    """Per file once (F2117): where each class defines tick out of line and where the first head of each class
    opens its block. A system was looked up by a scan of every file of its unit, once per system: 6254 scans in one
    run, 74 s of 194 s. The same text keeps its index; a changed text is read again."""
    held = TICK_FILES.get(path)
    if held is None or (held[0] is not text and held[0] != text):
        ticks, heads = {}, {}
        for found in TICK_DEF.finditer(text):
            ticks.setdefault(found.group(1), []).append(found.end())
        for found in CLASS_NAME.finditer(text):
            if found.group(1) not in heads:
                tail = CLASS_TAIL.match(text, found.end())
                if tail:
                    heads[found.group(1)] = tail.end()
        held = TICK_FILES[path] = (text, ticks, heads, [])
    return held


def tick_facts(path, text):
    """The functions of a file, the names its Registry parameters carry and its template arguments, read once."""
    held = tick_index(path, text)
    if not held[3]:
        held[3].append((function_bodies(text), set(REGISTRY_PARAM.findall(text)), template_arguments(text)))
    return held[3][0]


def tick_of(cls, texts):
    """The tick body of a class, the functions of its file and the registry names of the file."""
    for path, text in texts.items():
        for end in tick_index(path, text)[1].get(cls, ()):
            after = closing(text, end - 1, "(", ")")
            brace = text.find("{", after)
            if brace < 0 or re.sub(r"\b(const|override|noexcept|final)\b", "", text[after:brace]).strip():
                continue
            body = text[brace:closing(text, brace, "{", "}")]
            bodies, registry_names, parameters = tick_facts(path, text)
            return body, bodies, registry_names, path, parameters
    for path, text in texts.items():
        head_end = tick_index(path, text)[2].get(cls)
        if head_end is None:
            continue
        block = text[head_end - 1:closing(text, head_end - 1, "{", "}")]
        inline = INLINE_TICK.search(block)
        if not inline:
            continue
        after = closing(block, inline.end() - 1, "(", ")")
        brace = block.find("{", after)
        if brace < 0 or ";" in block[after:brace]:
            continue
        body = block[brace:closing(block, brace, "{", "}")]
        bodies, registry_names, parameters = tick_facts(path, text)
        return body, bodies, registry_names, path, parameters
    return None


ACCEPTANCE_PROGRAMS = "test_*_acceptance.cpp"
# a class template over one integer parameter that is a system, its registration as an instance, a constant of the
# file or of a class, the bound of an integer sequence, the literal name() returns and the name label() builds
TEMPLATE_SYSTEM = re.compile(
    r"template\s*<\s*(?:uint32_t|uint64_t|unsigned|size_t|int)\s+([A-Za-z_]\w*)\s*>\s*class\s+([A-Za-z_]\w*)\s*:"
    r"\s*public\s+(?:[\w:]+::)?System\b")
TEMPLATE_REGISTRATION = re.compile(
    r"add_system(?:_with)?<\s*([A-Za-z_]\w*)\s*<[^<>;]*>\s*>\s*\(\s*(?:ase::)?(?:ecs::)?Schedule::([A-Za-z]+)")
CONSTANT = re.compile(r"\bconstexpr\s+(?:uint32_t|uint64_t|unsigned|size_t|int)\s+([A-Z_][A-Z0-9_]*)\s*=\s*([^;]+);")
SEQUENCE_BOUND = re.compile(r"make_integer_sequence\s*<\s*\w+\s*,\s*([^<>]+?)\s*>")
NAME_RETURN = re.compile(r'\bname\s*\(\s*\)\s*const\s*override\s*\{\s*return\s*"([^"\\]+)"')
LABEL_TEXT = re.compile(r'"([A-Za-z_]\w*)"\s*\+\s*std::to_string\s*\(\s*([A-Za-z_]\w*)\s*\)')


def constant_value(expr, constants, depth=0):
    """The value of an integer expression of literals, operators and the named constants, or None when it names
    anything else (a suffix u or l is dropped, a hexadecimal literal read as such)."""
    if depth > 8:
        return None
    text = re.sub(r"\b0[xX]([0-9a-fA-F]+)[uUlL]*\b", lambda m: str(int(m.group(1), 16)), expr)
    text = re.sub(r"\b(\d+)[uUlL]+\b", r"\1", text)

    def named(found):
        value = constant_value(constants[found.group(0)], constants, depth + 1) if found.group(0) in constants else None
        return found.group(0) if value is None else str(value)

    text = re.sub(r"\b[A-Za-z_]\w*\b", named, text)
    if not re.fullmatch(r"[\d\s()+\-*/%]+", text):
        return None
    try:
        return int(eval(text.replace("/", "//"), {"__builtins__": {}}, {}))  # digits and operators alone, see above
    except (SyntaxError, ZeroDivisionError, ValueError):
        return None


def function_spans(text):
    """Every function the file defines, with its place: (last name, start of the name, open brace, end of body)."""
    spans = []
    for found in CALL.finditer(text):
        name = "".join(found.group(1).split()).split("::")[-1]
        if name in KEYWORDS:
            continue
        after = closing(text, found.end() - 1, "(", ")")
        tail = re.match(r"\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?(?:final\s*)?(?:->\s*[^{;]+)?\{",
                        text[after:])
        if tail is None or text[:found.start()].rstrip().endswith(("=", "(", ",", "return", "&&", "||", "!", "?")):
            continue
        brace = after + tail.end() - 1
        spans.append((name, found.start(), brace, closing(text, brace, "{", "}")))
    return spans


def enclosing(spans, at):
    """The innermost function whose body holds the place at."""
    inside = [span for span in spans if span[2] < at < span[3]]
    return max(inside, key=lambda span: span[2])[0] if inside else None


def sequence_bound(text, function, spans, constants, depth=0):
    """How many instances a fold of function registers: the bound of the std::make_integer_sequence a call of it
    hands, or of the call of the function that calls it with its parameter (lay_slice_system<N> inside the fold of
    lay_slice_systems)."""
    if function is None or depth > 4:
        return None
    heads = {span[1] for span in spans if span[0] == function}
    for call in re.finditer(r"\b%s\s*(?:<[^;(){}]*>)?\s*\(" % re.escape(function), text):
        if call.start() in heads:
            continue
        args = text[call.end() - 1:closing(text, call.end() - 1, "(", ")")]
        sequence = SEQUENCE_BOUND.search(args)
        if sequence:
            value = constant_value(sequence.group(1), constants)
            if value is not None:
                return value
            continue
        outer = enclosing(spans, call.start())
        if outer != function:
            value = sequence_bound(text, outer, spans, constants, depth + 1)
            if value is not None:
                return value
    return None


def class_block(text, cls):
    head = re.search(r"\b(?:class|struct)\s+" + re.escape(cls) + r"\b[^;{(]*\{", text)
    if not head:
        return None
    return text[head.end() - 1:closing(text, head.end() - 1, "{", "}")]


def instance_tick(text, path, cls, parameter, value, constants):
    """The tick of instance value of a class template: its block with the parameter put in, every constant of the
    class evaluated and every template argument the constants fix written as its number (DetCell<NEXT> of
    DetOwnerSystem<7> is DetCell<0>), so the storages of the instance are named as the run names them."""
    block = class_block(text, cls)
    if block is None:
        return None
    block = re.sub(r"\b%s\b" % re.escape(parameter), "%du" % value, block)
    local = dict(constants)
    local.update({name: expr for name, expr in CONSTANT.findall(block)})

    def fixed(found):
        number = constant_value(found.group(2), local)
        return found.group(0) if number is None else "%s<%d>" % (found.group(1), number)

    block = re.sub(r"\b([A-Z]\w*)\s*<([^<>;{}]*)>", fixed, block)
    inline = INLINE_TICK.search(block)
    if not inline:
        return None
    after = closing(block, inline.end() - 1, "(", ")")
    brace = block.find("{", after)
    if brace < 0 or ";" in block[after:brace]:
        return None
    body = block[brace:closing(block, brace, "{", "}")]
    return body, function_bodies(text), set(REGISTRY_PARAM.findall(text)), path, template_arguments(text)


def acceptance_systems(folders):
    """The systems the acceptance programs of the units register (F2079 6a): (unit, class, name, schedule, place, tick)
    as tick_of gives it. A plain class is read as a class of the tree; a class template over one integer parameter
    once per instance its registering fold runs over, named "<label><n>" as its label() builds it. An instance range
    the file does not fix is printed and gets no row: its systems tick alone, as before."""
    for folder in folders:
        tests = folder / "tests"
        if not tests.is_dir():
            continue
        # A CLASS OF THE TREE KEEPS ITS OWN TICK (B4048): a program that registers a system of its unit
        # (spt::SpatialQryRadSystem) holds no tick of it; read in the test file alone, the record lost its source and
        # took the alone mark of a name registered by two classes. The test file is read first, then the unit.
        own = None
        for path in sorted(tests.glob(ACCEPTANCE_PROGRAMS)):
            raw = source_text(path)
            text = blanked_text(path)
            place_of = lambda at: "%s:%d" % (path.relative_to(ROOT).as_posix(), text.count("\n", 0, at) + 1)
            raw_code = CADENCE.COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), raw)
            for found in CADENCE.REGISTRATION.finditer(text):
                cls = found.group(1).split("::")[-1]
                block = class_block(raw_code, cls)
                literal = NAME_RETURN.search(block) if block else None
                tick = tick_of(cls, {path: text})
                if tick is None:
                    own = unit_texts(folder) if own is None else own
                    tick = tick_of(cls, own)
                yield (folder.name, cls, literal.group(1) if literal else cls, found.group(2), place_of(found.start()),
                       tick)
            templates = {cls: parameter for parameter, cls in TEMPLATE_SYSTEM.findall(text)}
            constants = {name: expr for name, expr in CONSTANT.findall(text)}
            spans = function_spans(text)
            for found in TEMPLATE_REGISTRATION.finditer(text):
                cls = found.group(1)
                block = class_block(raw_code, cls)
                label = LABEL_TEXT.search(block) if block else None
                bound = sequence_bound(text, enclosing(spans, found.start()), spans, constants)
                if cls not in templates or label is None or bound is None:
                    print("acceptance %s: %s<...> has no instance range or label the file fixes; no row" % (
                        place_of(found.start()), cls))
                    continue
                for value in range(bound):
                    yield (folder.name, "%s<%d>" % (cls, value), "%s%d" % (label.group(1), value), found.group(2),
                           place_of(found.start()), instance_tick(text, path, cls, templates[cls], value, constants))


ANALYSE = {}  # "items": every system to analyse, "shared": what every analysis reads; laid before the workers fork


def analysed(index):
    """The access of one system of ANALYSE["items"] and the file its tick stands in, computed in a forked worker: each
    worker inherits the texts read before the fork and fills its own caches (F2124)."""
    found = ANALYSE["items"][index][5]
    if found is None:
        access = Access()
        access.alone("no tick body found in its unit")
        return access, ""
    hub_names, listened, hub_types, construct = ANALYSE["shared"]
    body, bodies, registry_names, path, parameters = found
    access = analyse(body, bodies, registry_names | {"registry", "reg", "r"}, hub_names, listened, hub_types,
                     construct, parameters, Helpers(path))
    return access, path.relative_to(ROOT).as_posix()


def collect():
    registrations, names_by_unit, names_any = CADENCE.scan()
    hub_names = hub_functions()
    listened = listened_storages()
    hub_types = hub_storage_types()
    construct = construct_keys()
    folders = {folder.name: folder for folder in CADENCE.unit_folders()}
    cache, systems = {}, {}

    def tree_systems():
        for unit, cls, schedule, place in registrations:
            name = names_by_unit.get(unit, {}).get(cls) or names_any.get(cls) or cls
            if unit not in cache:
                cache[unit] = unit_texts(folders[unit]) if unit in folders else {}
            yield unit, cls, name, schedule, place, tick_of(cls, cache[unit])

    # the analyses are independent of each other: they run on every core the operating system grants the run, in
    # contiguous chunks so a worker meets the files of one unit together; the records are merged in the order of the
    # systems, so the table stays the same (F2124: analyse took 37.135 s of 85.515 s on one core)
    ANALYSE["items"] = list(tree_systems()) + list(acceptance_systems(folders.values()))
    ANALYSE["shared"] = (hub_names, listened, hub_types, construct)
    workers = os.process_cpu_count() or 1
    chunk = max(1, len(ANALYSE["items"]) // (workers * 4))
    # A LOST WORKER ENDS THE RUN (register B4427): a process the kernel killed for memory never hands its chunk back,
    # and multiprocessing.Pool waited for it without end; the executor names the loss, and nothing is written
    try:
        with concurrent.futures.ProcessPoolExecutor(workers, multiprocessing.get_context("fork")) as pool:
            results = list(pool.map(analysed, range(len(ANALYSE["items"])), chunksize=chunk))
    except concurrent.futures.process.BrokenProcessPool:
        sys.exit("gen_system_access: one of %d worker processes was killed, most likely by the memory ceiling; no table "
                 "written" % workers)
    for (unit, cls, name, schedule, place, _), (access, source) in zip(ANALYSE["items"], results):
        previous = systems.get(name)
        # A KEY A SYSTEM READS AND WRITES STANDS IN BOTH LISTS (B4368): two writers of one key share a level, so only
        # the read keeps a system that adds to a value apart from the other writer whose number it adds to
        record = {"units": sorted(set((previous or {}).get("units", [])) | {unit}), "schedule": schedule,
                  "class": cls, "source": source, "reads": sorted(access.reads - access.writes),
                  "writes": sorted(access.writes), "ctx_reads": sorted(access.ctx_reads - access.ctx_writes),
                  "ctx_writes": sorted(access.ctx_writes), "hub": access.hub, "creates": access.creates,
                  "hub_reads": sorted(access.hub_reads), "hub_writes": sorted(access.hub_writes),
                  "hub_read_open": access.hub_read_open, "hub_write_open": access.hub_write_open,
                  "hub_open_why": list(access.hub_open_reasons),
                  "journal_writes": sorted(access.journal_writes), "journal_verbs": sorted(access.journal_verbs),
                  "why": list(access.reasons), "registered": place}
        if previous is not None and (previous["class"] != cls or previous["source"] != source):
            record["why"] = sorted(set(previous["why"]) | set(record["why"]) |
                                   {"one name registered by more than one class"})
        systems[name] = record
    return {name: systems[name] for name in sorted(systems)}


STRUCT_HEAD = re.compile(r"\bstruct\s+(?:alignas\s*\([^)]*\)\s*)?(\w+)\s*(?:final\s*)?\{")
TEMPLATE_TAIL = re.compile(r"template\s*<[^;{}]*>\s*$")
DATA_MEMBER = re.compile(r"^[\w:<>,\s\*&]+?[\s\*&]\w+\s*(?:\[[^\]]*\]\s*)*(?::\s*\d+\s*)?(?:=.*|\{.*\})?$", re.S)
NO_DATA_STATEMENT = re.compile(r"^(?:static\b|using\b|static_assert\b|friend\b)")
ACCESS_LABEL = re.compile(r"^(?:public|private|protected)\s*:\s*")
KIND_PLAIN = 1  # an empty struct: EnTT lays no page for it, its storage keeps no value per entity
KIND_PAYLOAD = 2  # a struct with data members: its storage keeps a value per entity
STORAGE_KINDS = {}  # FNV-1a of the short struct name → KIND_PLAIN or KIND_PAYLOAD, read once per run


def struct_kind(body):
    """The kind of one struct body (comments and literals blanked): KIND_PLAIN when it holds nothing but static
    members, aliases and assertions, KIND_PAYLOAD when every other statement is a data member, None for anything
    else (a function, a nested type, a statement this reading cannot tell): a storage of an unknown kind is read
    from its first element as before, never guessed."""
    statements = []
    depth = 0
    start = 0
    for index, char in enumerate(body):
        if char in "{(":
            depth += 1
        elif char in "})":
            depth -= 1
        elif char == ";" and depth == 0:
            statements.append(body[start:index].strip())
            start = index + 1
    if body[start:].strip():
        return None
    data = 0
    for statement in statements:
        statement = ACCESS_LABEL.sub("", statement)
        if not statement or NO_DATA_STATEMENT.match(statement):
            continue
        head = statement.split("=", 1)[0]
        if "(" in head or re.search(r"\b(?:operator|virtual|struct|class|union|enum)\b", head):
            return None
        if not DATA_MEMBER.match(statement):
            return None
        data += 1
    return KIND_PAYLOAD if data else KIND_PLAIN


def storage_kinds():
    """The kind of every struct of the project by the FNV-1a hash of its short name, the hash app.cpp
    refresh_present gives a storage of that type (register B4244, P0933): the row home book of ase-hub watches an
    empty storage of a known kind at once instead of asking it again on every release until it holds an element.
    A name whose structs differ in kind, a name read as unknown anywhere and two names of one hash are left out."""
    if STORAGE_KINDS:
        return STORAGE_KINDS
    kinds = {}
    for top in DEPFILE_ROOTS:
        base = ROOT / top
        if not base.is_dir():
            continue
        for unit in sorted(path for path in base.iterdir() if path.is_dir()):
            for sub in ("include", "src", "tests"):
                for folder, names, entries in os.walk(unit / sub):
                    names[:] = [name for name in names if not name.startswith("build")]
                    for entry in entries:
                        if not entry.endswith((".hpp", ".h", ".cpp")) or entry == TABLE_PATH.name:
                            continue
                        text = blanked_text(pathlib.Path(folder) / entry)
                        for found in STRUCT_HEAD.finditer(text):
                            if TEMPLATE_TAIL.search(text[max(0, found.start() - 200):found.start()]):
                                continue
                            end = closing(text, found.end() - 1, "{", "}")
                            kind = struct_kind(text[found.end():end - 1])
                            name = found.group(1)
                            kinds[name] = kind if kinds.get(name, kind) == kind else None
    by_hash = {}
    for name, kind in kinds.items():
        hashed = fnv1a(name)
        by_hash[hashed] = kind if kind is not None and by_hash.get(hashed, kind) == kind else 0
    STORAGE_KINDS.update({hashed: kind for hashed, kind in by_hash.items() if kind})
    return STORAGE_KINDS


def table_source(systems, version):
    """The generated C++ table: one row per system, every set as FNV-1a hashes in one pool."""
    pool = []
    rows = []
    catalogue = CADENCE.load_catalog().get("systems", {})
    for name, record in systems.items():
        flags = 0
        if record["why"]:
            flags |= FLAG_EXCLUSIVE
        if record["hub"] == "read":
            flags |= FLAG_HUB_READ
        if record["hub"] == "write":
            flags |= FLAG_HUB_WRITE
        if record["creates"]:
            flags |= FLAG_CREATES
        if record["hub_read_open"]:
            flags |= FLAG_HUB_READ_OPEN
        if record["hub_write_open"]:
            flags |= FLAG_HUB_WRITE_OPEN
        if record["converted"]:
            flags |= FLAG_CONVERTED
        first = len(pool)
        pool.extend(fnv1a(n) for n in record["reads"])
        pool.extend(fnv1a(n) for n in record["writes"])
        pool.extend(fnv1a("ctx:" + n) for n in record["ctx_reads"])
        pool.extend(fnv1a("ctx:" + n) for n in record["ctx_writes"])
        # a hub key hashes as its literal does ("X"_hs), so a key and the row kind of the same name meet
        pool.extend(fnv1a(n) for n in record["hub_reads"])
        pool.extend(fnv1a(n) for n in record["hub_writes"])
        # the class the row was read from: app.cpp plan_for names it when an object it does not describe is withheld
        # the last field is the catalogued cost of a round of Dissemination, the weight of the slice plan (B4413)
        rows.append("    {0x%08xu, %du, %du, %du, %du, %du, %du, %du, %du, \"%s\", %du},  // %s" % (
            fnv1a(name), flags, first, len(record["reads"]), len(record["writes"]), len(record["ctx_reads"]),
            len(record["ctx_writes"]), len(record["hub_reads"]), len(record["hub_writes"]), record["class"],
            int(catalogue.get(name, {}).get("round_us", 0)), name))
    pool_lines = []
    for start in range(0, len(pool), 8):
        pool_lines.append("    " + " ".join("0x%08xu," % value for value in pool[start:start + 8]))
    rights = "\n".join(" * " + line.strip() for line in RIGHTS)
    # the kinds ascending by hash, so storage_kind finds one in a binary search; a table without a kind keeps one
    # row of no name and no kind, which answers every name unknown
    kinds = sorted(storage_kinds().items())
    kind_lines = ["    {0x%08xu, %du}," % (hashed, kind) for hashed, kind in kinds] or ["    {0u, 0u},"]
    return TABLE_TEMPLATE.format(version=version, systems=len(rows), pool=len(pool), rights=rights,
                                 rows="\n".join(rows), pool_lines="\n".join(pool_lines) or "    0u,",
                                 kinds=len(kinds), kind_lines="\n".join(kind_lines))


TABLE_TEMPLATE = """/**
 * ASE CORE INFRASTRUCTURE IMPLEMENTATION
 *
 * @file        system_access_table.cpp
 * @brief       GENERATED access sets of every registered system, read by the parallel scheduler
 * @description GENERATED by core/ase-ecs/scripts/gen_system_access.py from the tick code of every registered
 *              system (F2079); never written by hand. One row per system name (FNV-1a, the hash of
 *              entt::hashed_string): its flags (alone, hub read, hub write, creates entities) and the storages and
 *              context entries it reads and writes, as hashes in one pool. App::run_schedule lets two systems of
 *              one schedule run side by side only when these sets do not conflict; a system without a row runs
 *              alone. {systems} rows, {pool} pool entries. Re-run the generator after any change of a system.
 *              Internal implementation detail of ase-ecs.
 *
 * @module      ase-ecs
 * @layer       1 (Core)
 * @category    process/computation
 * @usecase     usecase:100357 - run the tick loop
 * @actor       Entity Registry Steward (ENTIREGSTE)
 * @created     2026-12-17
 * @modified    2026-12-17
 * @version     {version}
 *
{rights}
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

#include <ase/ecs/internal/system_access.hpp>

namespace ase::ecs::internal {{

namespace {{

const SystemAccessRow ACCESS_ROWS[] = {{
{rows}
}};

const uint32_t ACCESS_POOL[] = {{
{pool_lines}
}};

// the kind of every struct of the project by the FNV-1a hash of its short name, ascending ({kinds} kinds)
const StorageKindRow STORAGE_KINDS[] = {{
{kind_lines}
}};

}}  // namespace

const SystemAccessRow* system_access_rows(size_t& count) noexcept {{
    count = sizeof(ACCESS_ROWS) / sizeof(ACCESS_ROWS[0]);
    return ACCESS_ROWS;
}}

const uint32_t* system_access_pool() noexcept {{
    return ACCESS_POOL;
}}

uint32_t storage_kind(uint32_t name) noexcept {{
    const size_t count = sizeof(STORAGE_KINDS) / sizeof(STORAGE_KINDS[0]);
    size_t low = 0u;
    size_t high = count;
    while (low < high) {{
        const size_t middle = low + (high - low) / 2u;
        if (STORAGE_KINDS[middle].name < name) {{
            low = middle + 1u;
        }} else {{
            high = middle;
        }}
    }}
    return low < count && STORAGE_KINDS[low].name == name ? STORAGE_KINDS[low].kind : STORAGE_KIND_UNKNOWN;
}}

}}  // namespace ase::ecs::internal
"""


def next_version(current_text, fresh_body):
    """The version of the table: kept while its body stays, raised by one build number when it changes."""
    found = re.search(r"@version\s+(\d+)\.(\d+)\.(\d+)\.(\d+)( \[\w+\])?", current_text)
    if not found:
        return "00.01.14.00001 [feat]"
    major, minor, patch, build = (int(found.group(i)) for i in range(1, 5))
    kind = found.group(5) or " [feat]"
    old_body = re.sub(r"@version[^\n]*", "", current_text)
    new_body = re.sub(r"@version[^\n]*", "", fresh_body)
    if old_body == new_body:
        return "%02d.%02d.%02d.%05d%s" % (major, minor, patch, build, kind)
    return "%02d.%02d.%02d.%05d%s" % (major, minor, patch, build + 1, kind)


def program_unit(source):
    """The unit name of an acceptance program (<unit>/tests/test_*_acceptance.cpp, ACCEPTANCE_PROGRAMS) whose file
    holds the tick, None for a tick of the product."""
    path = pathlib.PurePosixPath(source)
    return path.as_posix() if path.parent.name == "tests" and path.match(ACCEPTANCE_PROGRAMS) else None


def mark_converted(systems):
    """ARCH_ASE_SCHEDULE 6.1a migration step 1 (P1105 B2): a unit is converted when no system of it ticks alone (so
    its structural writes go through the journal and its hub keys are named) and no plain type a system of it writes
    is read or written by another system of the same schedule (a type written to its new state, T@next, is read from
    the start state and orders nobody). Every system whose units are all converted carries converted: its run_after
    edges order nothing, and its level comes from its access alone (rule 11).
    AN ACCEPTANCE PROGRAM IS A UNIT OF ITS OWN (B4368): the systems whose tick stands in <unit>/tests/
    test_*_acceptance.cpp run in the App of that program and in no other, so they are judged together, against the
    systems of the product and of their own program, and neither they nor the product inherit a reason of the other."""
    program_of = {name: program_unit(record["source"]) for name, record in systems.items()}
    users = {}
    for name, record in systems.items():
        for storage in record["reads"] + record["writes"]:
            users.setdefault((record["schedule"], storage), set()).add(name)

    def met(name, program, key):
        """Whether a system other than `name` that can run in one App with it reads or writes the storage of `key`."""
        return any(other != name and program_of[other] in (None, program) for other in users[key])

    plain = {}
    units_of = {}
    for name, record in systems.items():
        program = program_of[name]
        units_of[name] = record["units"] if program is None else [program]
        own = not record["why"] and not record["hub_read_open"] and not record["hub_write_open"] and not any(
            met(name, program, (record["schedule"], storage))
            for storage in record["writes"] if not storage.endswith("@next"))
        for unit in units_of[name]:
            plain[unit] = plain.get(unit, True) and own
    for name, record in systems.items():
        record["converted"] = all(plain[unit] for unit in units_of[name])
    return sum(1 for unit in plain if plain[unit]), len(plain)


def path_option(argv, name, default):
    """The path after name in argv, relative to the tree root unless absolute; default without name (AC-AVT-ECSGEN-0001
    counter: --check against a planted stale copy, never the tree's own table)."""
    if name not in argv or argv.index(name) + 1 >= len(argv):
        return default
    given = pathlib.Path(argv[argv.index(name) + 1])
    return given if given.is_absolute() else ROOT / given


DEPFILE_ROOTS = ("foundation", "core", "kernel", "modules", "plugins", "adapter", "shared", "servers")
DEPFILE_SKIPPED_FOLDER = re.compile(r"^(tests|build[^/]*)$")
DEPFILE_SOURCES = (("src", (".cpp", ".hpp")), ("include", (".hpp",)))


def depfile_inputs():
    """Every file a run reads and every folder a later file of the run could be laid into: the sources and headers
    of each unit under DEPFILE_ROOTS (its tests and build folders skipped, the generated table left out, or the step
    would never settle), the acceptance programs of each unit, this generator, the cadence generator and the row
    catalogue. The cadence catalogue is left out as the table is: the same command writes it (a BYPRODUCT in
    core/ase-ecs/CMakeLists.txt), and ninja refuses an output named as an input of its own edge as a cycle. A folder
    stands beside its files because its time moves when an entry is added or removed."""
    files, folders = set(), set()
    for top in DEPFILE_ROOTS:
        base = ROOT / top
        if not base.is_dir():
            continue
        folders.add(base)
        for unit in sorted(path for path in base.iterdir() if path.is_dir()):
            folders.add(unit)
            for sub, suffixes in DEPFILE_SOURCES:
                for folder, names, entries in os.walk(unit / sub):
                    names[:] = [name for name in names if not DEPFILE_SKIPPED_FOLDER.match(name)]
                    folders.add(pathlib.Path(folder))
                    files.update(pathlib.Path(folder) / entry for entry in entries
                                 if entry.endswith(suffixes) and entry != TABLE_PATH.name)
            tests = unit / "tests"
            if tests.is_dir():
                folders.add(tests)
                files.update(tests.glob(ACCEPTANCE_PROGRAMS))
    files.update(path for path in (HERE / "gen_system_access.py", HERE / "gen_system_cadence.py", ROW_CATALOGUE)
                 if path.is_file())
    return sorted(files) + sorted(folders)


def write_depfile(path, target):
    """Write the make rule `target: inputs` the build reads after the step, one input per line, spaces escaped."""
    lines = [target.replace(" ", "\\ ") + ":"] + [" " + str(item).replace(" ", "\\ ") for item in depfile_inputs()]
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(" \\\n".join(lines) + "\n", encoding="utf-8")
    print("wrote %s (%d inputs)" % (path.as_posix(), len(lines) - 1))


def main(argv):
    check = "--check" in argv
    json_path = path_option(argv, "--json", JSON_PATH)
    table_path = path_option(argv, "--table", TABLE_PATH)
    depfile = path_option(argv, "--depfile", None)
    if depfile is not None and not check:
        given = "--depfile-target" in argv and argv.index("--depfile-target") + 1 < len(argv)
        write_depfile(depfile, argv[argv.index("--depfile-target") + 1] if given else depfile.stem + ".stamp")
    systems = collect()
    converted_units, units = mark_converted(systems)
    alone = [s for s in systems.values() if s["why"]]
    print("units converted %d of %d, systems converted %d" % (
        converted_units, units, sum(1 for s in systems.values() if s["converted"])))
    free = [s for s in systems.values() if not s["why"]]
    print("systems %d, alone %d, side by side %d (hub write %d, hub read %d, hub none %d)" % (
        len(systems), len(alone), len(free), sum(1 for s in free if s["hub"] == "write"),
        sum(1 for s in free if s["hub"] == "read"), sum(1 for s in free if s["hub"] == "none")))
    reasons = {}
    for record in alone:
        for why in record["why"]:
            key = re.sub(r"to [\w:]+, defined", "to <callee>, defined", why)
            key = re.sub(r"registry\.\w+,", "registry.<member>,", key)
            key = re.sub(r"through [\w:]+", "through <helper>", key)
            key = re.sub(r"writes \w+, whose", "writes <component>, whose", key)
            reasons[key] = reasons.get(key, 0) + 1
    for key, count in sorted(reasons.items(), key=lambda item: -item[1]):
        print("  alone %5d: %s" % (count, key))
    writers = [s for s in free if s["hub"] == "write"]
    print("hub writers side by side %d: keys named %d, open write %d, open read %d" % (
        len(writers), sum(1 for s in writers if not s["hub_write_open"]),
        sum(1 for s in writers if s["hub_write_open"]), sum(1 for s in writers if s["hub_read_open"])))
    keyed = sorted(name for name in lane_keyed_writes() if not HUB_READ_VERB.match(name))
    print("hub writes a lane runs keyed %d: %s" % (len(keyed), ", ".join(keyed[:40])))
    opened = {}
    for record in writers:
        for why in record["hub_open_why"]:
            opened[why] = opened.get(why, 0) + 1
    for why, count in sorted(opened.items(), key=lambda item: -item[1])[:15]:
        print("  open %5d: %s" % (count, why))
    content = json.dumps({
        "_comment": "GENERATED by core/ase-ecs/scripts/gen_system_access.py from the tick of every registered system "
                    "(F2079); src/internal/system_access_table.cpp carries the same sets as hashes.",
        "_usecase": "usecase:100357 - run the tick loop",
        "systems": systems}, indent=1, ensure_ascii=False) + "\n"
    current_table = table_path.read_text(encoding="utf-8") if table_path.is_file() else ""
    probe = table_source(systems, "00.00.00.00000 [feat]")
    table = table_source(systems, next_version(current_table, probe) if current_table else "00.01.14.00001 [init]")
    current_json = json_path.read_text(encoding="utf-8") if json_path.is_file() else ""
    if check:
        # a path given alone is checked alone: the counter plants one stale copy, and the other stays the tree's
        fresh = current_json == content and current_table == table
        print("access table %s (%s, %s)" % ("current" if fresh else "stale", json_path.as_posix(), table_path.as_posix()))
        return 0 if fresh else 1
    if current_json != content:
        json_path.write_text(content, encoding="utf-8")
    if current_table != table:
        table_path.write_text(table, encoding="utf-8")
    print("wrote %s (%d bytes) and %s (%d bytes)" % (json_path.as_posix(), len(content), table_path.as_posix(),
                                                  len(table)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
