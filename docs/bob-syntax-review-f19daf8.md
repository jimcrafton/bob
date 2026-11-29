# bob: syntax review of `tests/programs/run`

Repo state reviewed: `main` at `f19daf8` ("bob phase 12 part 2", 2026-11-29). That is 71 programs and about 4,450 lines. This is a fresh review that doesn't build on earlier ones. I read the programs and checked a few rules in `docs/design.md` and `docs/grammar.md`. Nothing was compiled. Counts come from `grep`.

## Overall
bob reads well where it keeps to Smalltalk's main idea, keyword messages and blocks used everywhere: tasks, locks, contracts, iteration and construction. It reads worst in its declarations. Square brackets carry too many meanings, a parameter's label and name look alike, and the attributes are noisy. Most of the verbosity in the samples comes from scaffolding and the test harness, not from the core language.

---

## 1. Clarity and readability

### What works
- **Construction from fields:** `Point x: 1 y: 2`, `Account owner: ann balance: 5000`. There's no `new` and no hand-written constructors, and the call site names every field.
- **Concurrency reads like prose:** `{ self sumTo: 1000 } start`, `t wait`, `slow wait: 1 nanoseconds ifTimedOut: { -1 }`, `queue waitUntil: { [q] q count > 0 } then: { [q] q removeLast }`.
- **Lock scope is the block:** `totals use: { [t] t.apples := t.apples + n; }`. You can't touch the data without holding the lock, and `return` from inside still unlocks.
- **Pascal heritage where it helps:** `case n of { 1, 2, 3: {…} (4 to: 9): {…} } else {…}`, `type Percent := 0 to: 100`, `array of: int32 by: Opcode`, and `set of: Perm` as a bitmask. These are clear and fit systems work.
- **Conventional operator precedence** (`2 + 3 * 4 = 14`) is the right break from Smalltalk.

### Problems

**1. `[ ]` means at least six things.** It's used for array literals, block parameters, return types, grouping inside a type, subrange indexes (`by: [0 to: 511]`), and the return type inside a block type. The worst collision is between block types and block literals:

```
onHover: { [int32] }?          # type: no parameters, returns int32
{ [n] n * 2 }                  # literal: parameter n
onPress: { int32 [int32] };    # type: takes int32, returns int32
```

Inside braces, `[x]` is a parameter list in a literal and a result type in a type. Then you get declarations like `msg memset: … [[pointer to: uint8]?]` and `msg curried: a:int32 [{ int32 [Transform] }]`.

*Suggestion:* use a different mark for result types (`-> T` or `^T`; Smalltalk readers already know `^`). That frees `[ ]` for literals, parameters and grouping. A block type would become `{ int32 -> int32 }`.

**2. A parameter's label and its name look the same.** In `msg check: ok:bool id:int32` the reader has to know the rule that a second keyword means "rename" and a type means "compact". `check: ok:bool` looks like two selector parts. It gets worse with pointer types: `count:uint32 written:[pointer to: uint32]? overlapped:[pointer to: uint8]?`.

*Suggestion:* parenthesised bindings, `msg check: (ok: bool) id: (id: int32)`, or the Objective-C order `check:(bool)ok`. Either way the selector can be read off the left edge.

**3. Type syntax depends on position.**
```
words: array of: string          # local: no brackets
nums:[array of: int32]           # parameter: brackets required
[array of: string]               # return type: brackets
jobs: array of: [Task of: int64] # nested: brackets
```
The grammar has a reason (`paramType = typeTerm`), but one rule everywhere would be easier to learn. Either always bracket a type that is itself a message, or never bracket one.

**4. Asynchrony is invisible at the call site.** With `@[async]`, `a := self fib: n - 1` returns a `Task`, not an `int64`, and nothing in the send shows it. `{ … } start` is explicit and `@[async]` sends aren't. Type inference hides this further, since `a` gets no annotation. Consider marking async sends at the call site (`self fib: n - 1 async`, or just keeping `{ … } start`), or at least make `wait` on a non-Task a clear error message.

**5. Failure isn't in the signature.** `msg digit: n:int32 [int32]` can fail with `ParseError`, but only protocol messages may declare `@[fails: T]`. The caller learns about it from the docs or from the compiler.

**6. `ifFailed:` looks like part of the selector.** `p strict: 500 ifFailed: { … }` has the shape of the selector `strict:ifFailed:`, but it is a compiler form. It matches Smalltalk's `at:ifAbsent:`, but it's a pun: a reader can't tell whether `ifFailed:` is built in or a user message.

**7. `and`/`or` are both bitwise and logical.** `(6 and 3) = 2` sits next to `ok and x > 0`. The types settle it, but for readers of bit-twiddling driver code, `bitAnd:` or `&`/`|` would be clearer.

**8. The `error` section after `return`.** `return x + y; error { [e] … }` places handler code after the code that looks like the end of the message. It works (like Smalltalk's `ensure:`, or Go's defer in reverse), but it's the first thing a new reader trips on. `post` after `return` has the same issue, though the contract reading makes it more natural there.

**9. Small inconsistencies**
- `if (n = 0) {` (tasks.bob) and `if n <= 1 {` (factorial.bob) both appear. Pick one style and have the formatter enforce it.
- `} else {` and `}` followed by `else {` on a new line (locks.bob).
- `self fact: 5`, `factorial fact: 5` and `records add: p to: q` all reach the program class from inside `main:`.
- `extends extends { … }`: `extends` both opens a program's body and adds to a type, so a program named `extends` produces this.

---

## 2. Verbosity

### Too verbose
- **Program scaffolding:** all 71 programs wrap their code in `extends <program> { … }`, and `@[static]` appears 195 times. Allowing `msg` at unit level, implicitly static, would remove most of it. `factorial.bob` would be just the two messages.
- **Attributes:** `@[static] @[unsafe] msg`, `@[unsafe] @[static] msg` and `@[static, async] msg` all appear. `@[unsafe] (self bump: x address)` adds 11 characters to a one-word call. Common ones could become keywords (`static msg`, `unsafe msg`, `unsafe { }`), with `@[ ]` kept for the long tail (`align:`, `overflow:`, `reflect:`). At a minimum, fix one canonical order and spelling.
- **Integer widths:** 45 `asInt*`/`asUInt*`/`asReal*` conversions and 54 literal suffixes (`2i64`, `250u8`). Every `for` that adds to an `int64` needs `i asInt64`. Allowing implicit *widening* (int32 → int64 and uint8 → uint32 never lose information) would remove most of these while keeping narrowing explicit.
- **Optionals:** `while cursor <> nil { cursor ifNotNil: { [node] … } }` checks for nil twice (pointers.bob, closures.bob). Flow-sensitive narrowing (after `cursor <> nil`, `cursor` is `Node`) or an `if let`-style form (`if node := cursor { … }`) would fix it. `ifNotNil:` appears 28 times.
- **String building:** `f name + ":" + f typeName + "@" + f offset printString + "/" + f size printString + ";"`. String interpolation (`"{f name}:{f typeName}@{f offset}"`) would be the biggest readability gain for everyday code.
- **Tests:** 441 hand-numbered `failures := failures + (self check: … id: N)` lines. `check that:` already exists in contracts. A general `assert: cond` that reports file and line would turn each of those lines into `assert: c count = 5;`.
- **Passing failures on** needs a whole section: `error { [e] fail e; }`. A bare `fail;` in the section, or propagation by default when there's no section, would cover this.

### About right
- `ifTimedOut:`, `waitUntil:then:`, `keysAndValuesDo:`, `compare:swap:`: long, but every word says something.
- `return` and `;` cost a little compared with Smalltalk's `^` and `.`. They are familiar to C readers, and the block's last expression doubles as its value (`{ count := count + 1; count }`), which keeps blocks short.

### Too terse
Nothing much. `shl`/`shr` and `xor` are fine. `c succ` / `c pred` are Pascal-terse but well known.

---

## 3. Elegance and expressiveness

### Strong
- **One mechanism for many jobs.** Blocks with keyword messages cover tasks (`start`, `group start:`, `pool start:`), locks (`use:`, `waitUntil:then:`, `Semaphore use:`), iteration (`do:`, `timesRepeat:`), optionals (`ifNil:ifNotNil:`) and failure (`ifFailed:`). It is the most Smalltalk-like part of the language, and the best part.
- **Structured concurrency:** `Tasks run: { [group] … }` with the block's value as the result, plus `return`/`break` waiting for the group's tasks. This is clean and safe by construction.
- **Safety written as attributes on data:** `@[atomic]`, `@[mutex]`, `@[shareable]` (actor-style turns), `@[weak]`, `@[unowned]`, `@[stack]`, `@[align: 64]`, `@[packed]`. You describe the field and the compiler enforces the rest.
- **Open types:** `extends int32 { msg squared … }` and `extends Point implements Describable`. These are Smalltalk categories in a static language.
- **Compile-time evaluation** with the same language: `@[constant] CRC_TABLE := self crc32Table;`, `@[compiletime] { … compiler error: "…" }`, `Point meta size`.
- **Small, explicit unsafe regions,** with typed `port of: uint8`, `volatilePointer to: Regs` and `Cpu cpuid:`. This is a good vocabulary for drivers.

### Inconsistent or awkward
- **Field access has three styles.** Records use `r.x`. Classes use `p x` / `p x: 5` from outside, `x` inside, and also `other.x` inside the class (classes.bob, `plus:`). Pointers use `q.id := 7` for fields but `p contents: p contents + 1` for the whole value. One dot rule for "storage you can reach" and messages for behaviour would be more uniform. Or keep it, but then allow `p contents += 1`-style compound assignment.
- **Atomics are both a value and a cell.** `hits` reads as an `int64` (`return flag;`), but `hits add: 1` and `stats hits add: 5` treat it as an atomic cell. It's convenient, but it's unclear what `x := stats hits` gives you, and the answer differs from what `stats hits add: 5` implies.
- **A declaration constructs an object.** `c: Counter;` builds a default object, while `list: Handler?;` is `nil` and `fresh: Point;` is a value-initialised object. This is elegant once known, but a C or Swift reader expects an uninitialised or nil variable.
- **Errors are untyped values.** `fail 7`, `fail "odd"`, `fail ParseError empty` and `fail Problem text: …` are all legal. That's flexible, but handlers end up comparing `e = "odd"`, and nothing stops one message from failing with two unrelated types.
- **Distinct types need ceremony.** `Meters fromValue: self value + other value` to add two `Meters`. A way to carry a base type's operators across (`type Meters := int64 with arithmetic`) would help.

---

## 4. Features and functionality

### Well covered by the samples
Classes, records, protocols with defaults, itables, enums, sets, subranges, distinct and opaque types, closures with capture rules, weak and unowned references, errors and contracts (including on protocols and shareable classes), tasks, pools, groups, async messages, atomics, mutexes, semaphores, actors (`@[shareable]`), pointers, slices, ports, `Cpu`, C import and export with ABI details, compile-time evaluation, reflection with capability levels, overflow modes, alignment, Unicode strings (bytes, codepoints, graphemes), and runtime traps (27 trap programs).

That's a lot of systems-level surface for 71 programs, and the trap programs are a real asset: they document the failure semantics.

### Missing or not shown
| Feature | Status |
|---|---|
| User-defined containers or generics | `design.md` §4.5 plans type-returning compile-time messages (`RingBuffer of: T`). No sample yet. This is the biggest gap for kernel code (ring buffers, intrusive lists). |
| Multiple returns or tuples | In the design (`[int32, string]`), not in any sample |
| User-defined operators | The grammar allows `msg + other:Point`. No sample uses it. |
| Modules and imports | Designed (`bobimport.md`), no `import` in the run samples |
| String interpolation or formatting | Not present |
| General assertions | Only `check that:` inside contracts |
| Pattern matching or destructuring | `case` matches values and ranges only, with no record or optional patterns |
| Cascades | Ruled out by the design. Builder-style code (`ages at: … put: …` ×3) would benefit. |
| `defer` / `ensure:` | Only the scoped forms (`use:`, `Tasks run:`); nothing general for "run this on exit" |
| Checked `noalloc` / no-ARC regions for interrupt handlers | Not visible in the samples, even though `trapInterruptBound` hints at interrupt context |
| User iterators (`for x in myThing`) | Not shown for user classes |

---

## Priority recommendations
1. **Untangle `[ ]`:** give result types their own mark (`^T` or `-> T`). This one change fixes the block-type and block-literal collision and the `[[…]?]` nesting.
2. **Make parameter bindings visible:** parenthesised `(name: Type)`. Together with 1, this fixes most of the declaration readability.
3. **Remove the scaffolding:** unit-level `msg`, and keywords for `static` and `unsafe`.
4. **Narrow optionals by flow,** and allow implicit lossless integer widening.
5. **Show async and failure in signatures:** mark async sends at the call site and allow `@[fails:]` (or `fails T`) on every message.
6. **Ergonomics:** string interpolation, a general `assert:`, and a one-word way to pass failures on.
7. **Next features:** compile-time generic containers, then tuples and multiple returns, then `defer`/`ensure:`.

## Caveats
Not compiled or run. Counts are from `grep` over `tests/programs/run` at `f19daf8`. Rules attributed to the docs (compact parameters, `@[fails:]` only on protocols, no cascades, planned generics) come from reading `design.md`/`grammar.md`, not from testing the compiler.
