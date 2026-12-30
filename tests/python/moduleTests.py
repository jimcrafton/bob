"""Checks the `bob` Python module (docs/python.md); run by bobTests (Python.ModuleScriptPasses).

    python -I moduleTests.py <folder with bob.*.pyd> <tests/programs folder>

Prints one line per failed check and exits with the number of failures.
"""

import os
import sys
import tempfile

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
box = bob.analyze(programs + "/run/readableFields.bob").class_named("Queue")
check([(f.is_public, f.is_read_only) for f in box.fields] == [(True, True)] * 4, "readable fields")
check(not any(f.is_read_only for f in stats.fields), "fields in other sections")
shapes = bob.analyze(programs + "/run/abstractMessages.bob")
check([c.name for c in shapes.classes if c.is_abstract] == ["Shape", "Flat", "Blob", "Reader", "Dial", "Counter"], "abstract classes")
check(shapes.class_named("Shape").message("area").is_abstract and not shapes.class_named("Circle").message("area").is_abstract, "abstract messages")
check(all(f.owner == stats for f in stats.fields), "field owners")
check(not shapes.class_named("Shape").is_open and not shapes.class_named("Shape").message("area").is_open, "closed by default")
with tempfile.TemporaryDirectory() as folder:
    path = os.path.join(folder, "views.bob")
    with open(path, "w") as file:
        file.write("module views, 1.0.0 { interface { @[open] class View { msg area -> int32; @[open] msg draw { } msg show { } } } }")
    views = bob.analyze(path).class_named("View")
check(views.is_open and [m.selector for m in views.messages if m.is_open] == ["area", "draw"], "open classes and messages")

take = stats.message("take")
check(take is not None and take.result.name == "int64" and take.parameters == [], "take's signature")
kinds = [s.kind for s in take.sends]
check(kinds[0] == "lockOperation" and "arrayRemoveLast" in kinds, "take's send kinds: " + str(kinds))

calls = [s for s in unit.sends if s.kind == "directMethodCall" and s.selector == "hit"]
check(len(calls) == 1 and calls[0].target == stats.message("hit") and calls[0].target.owner == stats, "a send's target")
check(calls[0].dispatch.startswith("tier "), "dispatch text: " + calls[0].dispatch)
lines = [s.line for s in unit.sends]
check(lines == sorted(lines) and len(lines) > 100, "every send, in source order")

# The scalar types' messages are declared in bob's core.
scalars = bob.analyze_source(
    "program s, 1.0.0 { type Meters := int32; extends int32 { msg twice -> int32 { return self + self; } }\n"
    "msg main: (args: array) -> int32 { m := Meters fromValue: 2; far := m + m; n := 3 min: 4; return n twice; } }")
check(scalars.ok, "scalars analyze: " + str([str(d) for d in scalars.diagnostics]))
sent = {s.selector: s for s in scalars.sends}
smaller = sent["min:"].core
check(sent["min:"].target is None and smaller.extends.name == "int32" and smaller.owner is None, "min: comes from int32's core")
check(smaller.path == "bob:core/scalar.bob" and repr(smaller) == "<bob.Message int32 min:>", "where min: is: " + repr(smaller))
line = bob.core_source().split("\n")[smaller.line - 1]
check(line[smaller.column - 1 :].startswith("min: (other: int32)"), "min:'s place in the core: " + line)
check(sent["twice"].core is None and sent["twice"].target.extends.name == "int32" and sent["twice"].target.path == "<source>", "an extension's own message")
meters = [s for s in scalars.sends if s.selector == "+" and s.result.name == "Meters"][0]
check(meters.core.result.name == "int32", "a distinct type uses its base's +")
offered = [m.selector for m in meters.result.core_messages]
check("abs" in offered and "asInt64" in offered and "seconds" not in offered, "what Meters understands: " + str(offered))
check(stats.message("take").sends[0].core is None, "a lock's message isn't the core's")

sorts = bob.analyze_source("program s, 1.0.0 { msg main: (args: array) -> int32 { a := [2, 1]; a sort; return 0; } }")
sort = [s for s in sorts.sends if s.selector == "sort"][0].target
check(sort.path == "bob:core/containers.bob", "where sort is: " + sort.path)
line = bob.core_source(sort.path).split("\n")[sort.line - 1]
check(line[sort.column - 1 :].startswith("sort {"), "sort's place in the core: " + line)

add = stats.message("addApples:")
check([(p.name, str(p.type)) for p in add.parameters] == [("n", "int64")], "parameters")
check(add.failure is None, "addApples: can't fail")

# Inferred failure (design §5.6 item 4).
errors = bob.analyze(programs + "/run/errorHandling.bob")
parser = errors.class_named("Parser")
check(errors.ok and str(parser.message("digit:").failure) == "ParseError", "digit: fails with ParseError")
check(parser.message("digitOrZero:").failure is None, "digitOrZero: handles it")
check(str(parser.message("strict:").failure) == "Problem", "strict: converts it to a Problem")
check(any(s.kind == "failureHandler" for s in errors.sends), "x ifFailed { } is a failureHandler send")

# Diagnostics come with stable codes and positions.
bad = bob.analyze_source('program p, 1.0.0 { msg main: (args: array) -> int32 { return "x"; } }')
check(not bad.ok and bad.diagnostics[0].code == "sema.typeMismatch" and bad.diagnostics[0].line == 1, "a type error")

# A fix-it: the old setter form `b n: 1` becomes `b n := 1` (phase 15).
old = 'program p, 1.0.0 { class B { public { n: int64; } } msg main: (args: array) -> int32 { b: B; b n: 1; return 0; } }'
fixes = bob.analyze_source(old).diagnostics[0].fix_its
check(len(fixes) == 1 and old[fixes[0][0]:fixes[0][1]] == "n:" and fixes[0][2] == "n :=", "a setter fix-it: " + repr(fixes))

# Allocation effects (phase 16): declared and inferred noalloc, pass-through blocks, reasons.
effects = bob.analyze(programs + "/run/noalloc.bob")
ring = effects.class_named("Ring") if effects.ok else None
check(ring is not None and ring.message("sum").is_noalloc and not ring.message("sum").may_allocate, "Ring sum is proven noalloc")
check(ring is not None and ring.message("each:").runs_blocks == ["f"], "each: runs its block 'f'")
labels = effects.class_named("Node").message("labelBytes") if effects.ok else None
check(labels is not None and not labels.is_noalloc and not labels.may_allocate, "labelBytes is inferred noalloc")
main = [m for m in effects.messages if m.selector == "main:"] if effects.ok else []
check(len(main) == 1 and main[0].may_allocate and main[0].allocation_reason.startswith("main: "), "main may allocate, with a reason")

# A @[mutating] message (phase 23), and its value once changed.
changing = bob.analyze_source('program p, 1.0.0 { extends int32 { @[mutating] msg up { self := self + 1; } } '
                              'msg main: (args: array) -> int32 { n := 1; m := n up; return m; } }')
ups = [s for s in changing.sends if s.selector == "up"] if changing.ok else []
check(len(ups) == 1 and ups[0].target.is_mutating and ups[0].answers_receiver, "'up' changes its receiver and answers it")

# A payload enum (phase 13): its payload members and their types.
tokens = bob.analyze_source('program p, 1.0.0 { enum Token { number: int64; open; } '
                            'msg main: (args: array) -> int32 { t := Token number: 1; return 0; } }')
token = tokens.enums[0] if tokens.ok else None
check(token is not None and token.has_payloads and token.members == ["number", "open"], "a payload enum's members")
check(token is not None and [(p.name, p.type.name) for p in token.payloads] == [("number", "int64")], "a payload enum's payloads")

pairs = bob.analyze_source('program p, 1.0.0 { class K { msg pair -> tuple [count: int32, name: string] { return [count: 1, name: "a"]; } } '
                           'msg main: (args: array) -> int32 { return 0; } }')
pair = pairs.classes[0].messages[0].result if pairs.ok else None
check(pair is not None and pair.kind == "tuple" and pair.name == "tuple [count: int32, name: string]", "a tuple result's kind and name")
check(pair is not None and [(label, t.name) for label, t in pair.elements] == [("count", "int32"), ("name", "string")],
      "a tuple's elements")

areas = bob.analyze_source('program p, 1.0.0 { class K { msg area: (f: block { width: int32, height: int32 -> int32 }) -> int32 '
                           '{ return f width: 2 height: 3; } } msg main: (args: array) -> int32 { return 0; } }')
area = areas.classes[0].messages[0].parameters[0].type if areas.ok else None
check(area is not None and area.name == "block { width: int32, height: int32 -> int32 }", "a labelled block type's name")
check(area is not None and [(label, t.name) for label, t in area.parameters] == [("width", "int32"), ("height", "int32")],
      "a labelled block's parameters")

# What reaches an 'error' section (D9): every type its body fails with.
sections = bob.analyze_source('program p, 1.0.0 { enum A { x; } class C { msg go: (n: int32) { if n = 0 { fail A x; } fail "no"; '
                              'error { } } msg plain { } } msg main -> int32 { return 0; } }')
reached = [[t.name for t in m.section_errors] for m in sections.classes[0].messages] if sections.ok else None
check(reached == [["A", "string"], []], "section_errors: " + repr(reached))

# A used send of a message with no result answers its receiver (D16).
answers = bob.analyze_source('program p, 1.0.0 { class C { msg go { } } '
                             'msg main: (args: array) -> int32 { c: C; d := c go; c go; return 0; } }')
goes = [(s.answers_receiver, s.result.name if s.result else None) for s in answers.sends if s.selector == "go"]
check(goes == [(True, "C"), (False, None)], "sends that answer their receiver: " + repr(goes))

# init and destroy (phase 18): reached through the class, not in its messages.
cleanup = bob.analyze_source('program p, 1.0.0 { class Log { public { text: string; } msg add: (s: string) { text := text + s; } } '
                             'class Base { public { log: Log; } msg init { log add: "i"; } msg destroy { log add: "d"; } } '
                             'class Leaf inherits Base { msg destroy { log add: "l"; } } class Plain { } '
                             'msg main: (args: array) -> int32 { return 0; } }')
base = cleanup.class_named("Base") if cleanup.ok else None
leaf = cleanup.class_named("Leaf") if cleanup.ok else None
plain = cleanup.class_named("Plain") if cleanup.ok else None
check(base is not None and base.init is not None and base.init.is_init and not base.init.is_destroy, "Base has an init")
check(base is not None and base.destroy is not None and base.destroy.is_destroy and base.destroy.owner == base, "Base has a destroy")
check(base is not None and [m.selector for m in base.messages] == [], "init and destroy aren't in messages")
check(base is not None and [s.selector for s in base.destroy.sends] == ["add:"], "a destroy's sends: " +
      repr([s.selector for s in base.destroy.sends] if base and base.destroy else None))
check(base is not None and base.destroy.failure is None and base.destroy.line == 1, "a destroy can't fail and has a position")
check(leaf is not None and leaf.init is None and leaf.destroy is not None and leaf.destroy != base.destroy, "Leaf has its own destroy only")
check(plain is not None and plain.init is None and plain.destroy is None, "Plain has neither")
destroySends = [s for s in cleanup.sends if s.selector == "add:"] if cleanup.ok else []
check(len(destroySends) == 3, "unit sends include init and destroy bodies: " + str(len(destroySends)))

# `supports:` names what it asks about, and a narrowed read has the type its send needs.
asking = bob.analyze_source('program q, 1.0.0 { @[protocol] class Barker { msg bark; } class A { } class D inherits A implements Barker { msg bark { } } '
                            'msg f: (a: A) { if a supports: Barker { a bark; } } msg main: (args: array) -> int32 { return 0; } }')
kinds = [(s.kind, s.selector) for s in asking.sends] if asking.ok else []
check(("objectSupports", "supports:") in kinds and ("dynamicSend", "bark") in kinds, "a supports: test and the send it allows: " + str(kinds))

# Class values: `Class of: C` names C, and a send to one has its target.
classes = bob.analyze_source('program p, 1.0.0 { class A { public { n: int32; } @[static] msg kind -> int32 { return 1; } } '
                             'class B inherits A { @[static, override] msg kind -> int32 { return 2; } } '
                             'class Pen { public { sort: Class of: A; any: Class; } } '
                             'msg main: (args: array) -> int32 { c := (Pen sort: B any: A) sort; return c kind; } }')
pen = classes.class_named("Pen") if classes.ok else None
sorts = {f.name: f.type for f in pen.fields} if pen else {}
check(pen is not None and str(sorts["sort"]) == "Class of: A" and sorts["sort"].kind == "classObject" and str(sorts["sort"].instance) == "A",
      "a Class of: A field: " + "; ".join(str(d) for d in classes.diagnostics))
check(pen is not None and sorts["any"].name == "Class" and sorts["any"].instance is None, "a Class field")
kindSends = [s for s in classes.sends if s.selector == "kind"]
check(len(kindSends) == 1 and kindSends[0].kind == "classVtableCall" and kindSends[0].target.owner.name == "A", "a send to a class value")

# Blocks (D18): the same answers as `b meta …`.
blocks = bob.analyze_source('program p, 1.0.0 { msg counter -> block { -> int32 } { return { count := count + 1; return count; } context: [count: 0]; } '
                            'msg main: (args: array) -> int32 { n := 3; add := { [x: int32] return x + n; }; '
                            'plain := { [x: int32] return x; }; return (add run: 1) + (plain run: 2); } }')
found = blocks.blocks if blocks.ok else []
check([b.representation for b in found] == ["heapClosure", "stackFunction", "function"], "block representations: " +
      repr([b.representation for b in found]))
check(len(found) == 3 and found[0].escapes and found[0].escape_reason == "returned" and found[0].context == [("count", "box")],
      "a returned counter keeps its context entry in a box")
check(len(found) == 3 and not found[1].escapes and found[1].context == [("n", "reference")], "a stack block reads n in place")
check(len(found) == 3 and found[2].context == [] and found[2].type.name == "block { int32 -> int32 }" and found[2].line == 1, "a plain block")

# Where code runs.
panes = bob.analyze_source('program p, 1.0.0 { @[executor] ui; @[runsOn: ui] class Pane { msg paint { } } class Wide inherits Pane { } class Note { msg f { } } '
                           '@[runsOn: ui] msg g { } msg main: (args: array) -> int32 { return 0; } }')
check(panes.ok and [c.executor for c in panes.classes] == ["ui", "ui", None], "the executor of a class")
check([c.messages[0].executor for c in (panes.class_named("Pane"), panes.class_named("Note"))] == ["ui", None], "the executor of its messages")
check([m.executor for m in panes.messages] == ["ui", None], "the executor of the program's messages")

# A module and the program that imports it: imports are found next to the source.
shapes = bob.analyze(programs + "/modules/geometry.bob")
check(shapes.kind == "module" and shapes.ok, "a module: " + "; ".join(str(d) for d in shapes.diagnostics))

try:
    bob.analyze(programs + "/no such file.bob")
    check(False, "a missing file raises")
except ValueError:
    pass

sys.exit(failures)
