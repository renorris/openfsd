#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The schemas of the sweatbox's files (docs/schemas/) against the files the unit tests read and
write (tests/fixtures/sweatbox/) and those of the manual (docs/examples/sweatbox/): each is valid, the every.* files and the
scenario with several airports, which have every member the reader knows (test_sbx_native.c), have nothing the schemas do not describe and nothing is missing in
them, and files that are wrong are refused.

usage: python3 tests/contract/schema_check.py      (needs: pip install jsonschema)
"""
import copy, glob, json, os, sys

import jsonschema

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FIXTURES = os.path.join(ROOT, "tests/fixtures/sweatbox")
EXAMPLES = os.path.join(ROOT, "docs/examples/sweatbox")
failures = 0


def load(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def fail(text):
    global failures
    failures += 1
    print("FAIL", text)


def check(schema, value):
    """What is wrong with it, or None."""
    found = jsonschema.exceptions.best_match(jsonschema.Draft202012Validator(schema).iter_errors(value))
    return found and f"{'/'.join(map(str, found.absolute_path))}: {found.message[:200]}"


def described(schema, value, root, seen, path=""):
    """Walk a value along the parts of the schema that describe it: which properties it has goes into
    seen, and a member without a description is a failure."""
    parts, todo = [], [schema]
    while todo:
        s = todo.pop()
        if "$ref" in s:
            todo.append(root["$defs"][s["$ref"].split("/")[-1]])
        for word in ("anyOf", "oneOf"):
            todo += [x for x in s.get(word, []) if not check({**x, "$defs": root.get("$defs", {})}, value)]
        if "if" in s:
            todo.append(s["else"] if check(s["if"], value) else s["then"])
        parts.append(s)
    if isinstance(value, dict):
        if path and value.get("format") == "openfsd airport":
            return  # an airport in a scenario: airport.schema.json has it
        for name, v in value.items():
            has = [s for s in parts if name in s.get("properties", {})]
            free = [s for s in parts if isinstance(s.get("additionalProperties"), dict)]  # any name: a departure's
            if not has and not free:
                fail(f"{path}/{name} is not in the schema")
            for s in has:
                seen.add(id(s["properties"][name]))
                described(s["properties"][name], v, root, seen, f"{path}/{name}")
    elif isinstance(value, list):
        for s in parts:
            for v in value if "items" in s else []:
                described(s["items"], v, root, seen, path + "[]")


def properties(node, path=""):
    if isinstance(node, dict):
        for name, s in node.get("properties", {}).items() if isinstance(node.get("properties"), dict) else []:
            yield f"{path}/{name}", s
        for key, s in node.items():
            yield from properties(s, f"{path}/{key}" if key != "properties" else path)
    elif isinstance(node, list):
        for i, s in enumerate(node):
            yield from properties(s, f"{path}[{i}]")


def change(value, path, new):
    value = copy.deepcopy(value)
    at = value
    for key in path[:-1]:
        at = at[key]
    if new is None:
        del at[path[-1]]
    else:
        at[path[-1]] = new
    return value


WRONG = {
    "airport": [
        (["version"], 2), (["format"], "openfsd scenario"), (["elevation"], "12"), (["variation"], 3), (["variation"], "-3W"),
        (["runways", 0, "ends"], []), (["runways", 0, "ends", 0, "at"], None), (["runways", 0, "ends", 0, "exit"], "up"),
        (["runways", 0, "ends", 0, "at"], [91, 0]), (["taxiways", 0, "lines", 0], [[10, 20]]), (["taxiways", 0, "name"], ""),
        (["holds", 0, "kind"], "stop"), (["stands", 0, "size"], "G"), (["stands", 0, "airlines"], "RCH"),
        (["frequencies", 0, "mhz"], 118.6), (["pavement", 0, "outline"], [[10, 20], [10, 21]]), (["notes"], 5),
        (["stands", 0, "airlines"], ["RCH"] * 17), (["callsigns", "jets"], ["RCH"] * 129),
    ],
    "scenario": [
        (["version"], None), (["aircraft", 1, "callsign"], None), (["aircraft", 1, "at"], None), (["aircraft", 1, "squawk"], 2000),
        (["aircraft", 1, "squawk"], "20000"), (["aircraft", 1, "engine"], "rocket"), (["aircraft", 1, "after"], -1),
        (["aircraft", 2, "at", "distance"], None), (["aircraft", 2, "at", "stand"], "T-1"), (["aircraft", 4, "at"], {"altitude": 900}),
        (["aircraft", 1, "plan", "rules"], "I"), (["aircraft", 1, "do"], "ct"), (["aircraft", 0, "notes"], {}),
        (["aircraft", 0, "after"], 5), (["aircraft", 1, "notes"], "x" * 512), (["title"], "x" * 256),
        (["top_altitudes", "LUMI"], 50), (["top_altitudes", "LUMI"], "FL140"), (["top_altitudes", "2"], 5000),
    ],
}

# In several.scenario.json.
SEVERAL = [
    (["version"], 3), (["airports"], "ZZZB"), (["airports", 0], "ZZZ-B"), (["airports", 0], "ZZZZZZZB"), (["airports", 0], {"run": "by itself"}),
    (["airports", 1, "run"], "alone"), (["airports", 1, "icao"], None), (["airports", 1, "top_altitudes", "LUMI"], 50),
    (["airports", 2, "layout"], "ZZZ9"), (["airports", 2, "layout", "format"], "openfsd scenario"), (["aircraft", 2, "at", "airport"], "ZZZ 9"),
    (["aircraft", 2, "at", "airport"], 9), (["airports"], ["ZZZB"] * 16),
]

for kind in ("airport", "scenario"):
    schema = load(os.path.join(ROOT, f"docs/schemas/{kind}.schema.json"))
    jsonschema.Draft202012Validator.check_schema(schema)
    files = sorted(glob.glob(os.path.join(FIXTURES, f"*.{kind}.json")) + glob.glob(os.path.join(EXAMPLES, f"*.{kind}.json")))
    seen = set()
    for path in files:
        wrong = check(schema, load(path))
        if wrong:
            fail(f"{os.path.basename(path)}: {wrong}")
    every = load(os.path.join(FIXTURES, f"every.{kind}.json"))
    described(schema, every, schema, seen)
    several = load(os.path.join(FIXTURES, "several.scenario.json"))
    if kind == "scenario":
        described(schema, several, schema, seen)
    for path, s in properties(schema):
        if s is not False and id(s) not in seen and "/anyOf" not in path and "/layout/" not in path:
            fail(f"every.{kind}.json does not have {path}")
    for path, new in WRONG[kind]:
        if not check(schema, change(every, path, new)):
            fail(f"{kind}: {path} = {new!r} is taken")
    for path, new in SEVERAL if kind == "scenario" else []:
        if not check(schema, change(several, path, new)):
            fail(f"{kind}: {path} = {new!r} is taken")
    if isinstance(every.get("airport"), dict):
        wrong = check(load(os.path.join(ROOT, "docs/schemas/airport.schema.json")), every["airport"])
        if wrong:
            fail(f"every.{kind}.json: its airport: {wrong}")
    print(f"{kind}: {len(files)} files, {len(seen)} members, {len(WRONG[kind])} wrong files")
sys.exit(failures > 0)
