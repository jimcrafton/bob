"""Checks the `bob` Python module (docs/python.md); run by bobTests (Python.ModuleScriptPasses).

    python -I moduleTests.py <folder with bob.*.pyd> <tests/programs folder>

Prints one line per failed check and exits with the number of failures.
"""

import sys

sys.path.insert(0, sys.argv[1])
programs = sys.argv[2]

import bob  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print("FAILED:", what)


# Phase 10's exit criterion: a script enumerates the classes and sends in a module.
unit = bob.analyze(programs + "/run/locks.bob")
check(unit.ok and unit.kind == "program" and unit.name == "locks", "locks.bob analyzes as program 'locks'")
check([c.name for c in unit.classes] == ["Stats", "Gauge"], "classes in declaration order")
check([r.name for r in unit.records] == ["Totals"] and unit.enums[0].members == ["idle", "busy", "done"], "records and enums")

stats = unit.class_named("Stats")
check(stats is not None and stats.is_synchronized and not stats.is_shareable, "Stats is shareable by its fields")
locks = {f.name: f.lock for f in stats.fields}
check(locks["hits"] == "atomic" and locks["queue"] == "mutex", "field locks")
check(all(f.owner == stats for f in stats.fields), "field owners")

take = stats.message("take")
check(take is not None and take.result.name == "int64" and take.parameters == [], "take's signature")
kinds = [s.kind for s in take.sends]
check(kinds[0] == "lockOperation" and "arrayRemoveLast" in kinds, "take's send kinds: " + str(kinds))

calls = [s for s in unit.sends if s.kind == "directMethodCall" and s.selector == "hit"]
check(len(calls) == 1 and calls[0].target == stats.message("hit") and calls[0].target.owner == stats, "a send's target")
check(calls[0].dispatch.startswith("tier "), "dispatch text: " + calls[0].dispatch)
lines = [s.line for s in unit.sends]
check(lines == sorted(lines) and len(lines) > 100, "every send, in source order")

add = stats.message("addApples:")
check([(p.name, str(p.type)) for p in add.parameters] == [("n", "int64")], "parameters")
check(add.failure is None, "addApples: can't fail")

# Inferred failure (design §5.6 item 4).
errors = bob.analyze(programs + "/run/errorHandling.bob")
parser = errors.class_named("Parser")
check(errors.ok and str(parser.message("digit:").failure) == "ParseError", "digit: fails with ParseError")
check(parser.message("digitOrZero:").failure is None, "digitOrZero: handles it")
check(str(parser.message("strict:").failure) == "Problem", "strict: converts it to a Problem")
check(any(s.kind == "failureHandler" for s in errors.sends), "x ifFailed: { } is a failureHandler send")

# Diagnostics come with stable codes and positions.
bad = bob.analyze_source('program p, 1.0.0 { extends p { @[static] msg main: args:array -> int32 { return "x"; } } }')
check(not bad.ok and bad.diagnostics[0].code == "sema.typeMismatch" and bad.diagnostics[0].line == 1, "a type error")

# A payload enum (phase 13): its payload members and their types.
tokens = bob.analyze_source('program p, 1.0.0 { enum Token { number: int64; open; } '
                            'extends p { @[static] msg main: args:array -> int32 { t := Token number: 1; return 0; } } }')
token = tokens.enums[0] if tokens.ok else None
check(token is not None and token.has_payloads and token.members == ["number", "open"], "a payload enum's members")
check(token is not None and [(p.name, p.type.name) for p in token.payloads] == [("number", "int64")], "a payload enum's payloads")

# A module and the program that imports it: imports are found next to the source.
shapes = bob.analyze(programs + "/modules/geometry.bob")
check(shapes.kind == "module" and shapes.ok, "a module: " + "; ".join(str(d) for d in shapes.diagnostics))

try:
    bob.analyze(programs + "/no such file.bob")
    check(False, "a missing file raises")
except ValueError:
    pass

sys.exit(failures)
