# bob — Language & Implementation Design (draft 0.1)

Status (2027-01-01): the record of what was decided and why. Phases 0–33 and generics are built, `bobc` and its programs run on Windows x64 and on macOS arm64 (§11.8), and `bobc --target=linux` builds hosted Linux x86-64 programs (§11.7; `bobc` itself doesn't run on Linux yet). `roadmap.md` has what comes next, and `semantics.md` and `grammar.md` say what the compiler does today. Older examples here keep the syntax of their time, such as `msg at: i:int64` for `msg at: (i: int64)`. Items marked **[Proposed]** are recommendations; items marked **[Open]** need a decision.
Source material: `docs/bob-plan.txt`, `D:\code\scratch-lang` (grammar_ideas.txt, syntax_ideas.txt, tests/*.scratch, src/scratch_runtime.*).

---

## 1. Goals and non-goals

Goals
- Smalltalk-80 flavoured syntax: everything *reads* as a message send.
- Statically typed. No untyped/dynamic variables.
- The compiler resolves as many sends statically as it can; only the remainder goes through a runtime `msgSend` in the style of `objc_msgSend`.
- Practical for systems work, up to and including an OS kernel (freestanding profile).
- Memory safe by default: ARC (Swift-like), bounds checks, no null for non-optional refs, no raw pointers outside `unsafe`.
- First-class built-in `string`, `array`, `dictionary`, `set`; the allocator knows the type and size of every block.
- Correct string handling: UTF-8 internally, with separate byte, codepoint and grapheme views, and no implicit byte-buffer conversions.
- Compile-time execution: code can send messages at compile time.
- Reflection, gated by security levels.
- Toolchain: C++20, CMake, LLVM backend, our own runtime, no MSVC C runtime.

Guiding principle
- **Smalltalk elegance where possible, practicality always.** The test is whether an OS kernel *and its drivers* can be written in bob. When the elegant form and the practical form conflict, practical wins, and the elegant form is offered as sugar on top where it can be.
- What "drivers" demands of the language:
  - no hidden allocations or hidden dispatch on hot or interrupt paths;
  - exact, C-compatible layouts;
  - volatile MMIO access;
  - port I/O and inline asm;
  - interrupt-safe code (no ARC traffic or allocation inside an interrupt handler unless explicitly allowed);
  - control over memory placement (DMA-able, aligned, physically contiguous via allocator hooks);
  - deterministic cleanup.
- Any feature that costs at runtime has to make that cost visible (for example `--explain-dispatch`) and must be avoidable.

Non-goals (for now)
- A tracing GC, cycle collector or image-based Smalltalk environment.
- Smalltalk's "everything is a heap object". Primitives stay raw machine values.
- Dynamic typing or `doesNotUnderstand:`-driven programming as a primary style.

---

## 2. Lessons carried over from scratch-lang

| Area | scratch-lang state | Carry forward / change |
|---|---|---|
| Lexer/Parser | Hand-written recursive descent, ~5k lines | Keep the hand-written approach and rewrite it cleanly for the revised grammar |
| Grammar | `program`/`lib`/`module` + version, `namespace`, `class`/`record`/`extends`, `public`/`private` scope blocks, `@[flags]`, `msg` declarations, `[T]` return types (now `-> T`, §3.6), `#` comments, `#{ }#` block comments, `:=` | Keep almost all of it (see §3) |
| Keyword sends | `f add: 3 @num2: 5` | Drop the `@` and use Smalltalk-style keyword tokens (see §3.4) |
| Entry point | `msg main: args:array -> int32 { … }` at unit level | Keep. **D6 (decided 2026-12-12, built 2026-12-12 in P19-03):** written at unit level, without the old `extends <program> { … }` wrapper or `@[static]` (§3.6) |
| Runtime | C API (`Runtime_*`), no CRT, kernel32/user32/shell32 only, own `memset`/`memcpy`, `_fltused`, `/GS-`, custom entry point | Keep the strategy. Remove `<functional>`/`<string>` from the runtime (they drag in the CRT/STL). Add `__chkstk`, `memmove`, `memcmp` |
| Type descriptors | `Runtime_TypeDescriptor` enum, duplicated in compiler and runtime | Generate one shared header for both sides |
| Containers | Type-erased arrays/hashtables/dictionaries keyed by type descriptor | Keep type-erased runtime containers. The compiler infers element types and passes stride/type info (§4.5) |
| Strings | `char`-based, byte indexed | Replace with the UTF-8 design (§7) |
| Compile-time model | `compiletime.h` has Class/Record/Message/ScopedEnvironment | Re-derive it as a typed semantic model, built to be scriptable (§11.4) |

**Reference model: Borland Object Pascal.** When a design question comes up (units and modules, the compilation model, language semantics), look first at how Borland's Object Pascal (Turbo Pascal 4 onwards, Delphi) handled it, and aim for that as often as possible. It's the reference for what works right. Where bob departs from it, the design says so and why. Phase 7's module system follows its unit model (§11.5).

---

## 3. Syntax

The exact grammar the parser implements, including the disambiguation rules settled in phase 1 (contextual keywords, `;` optional before `}`, same-line rule for block receivers, bracketed parameter types), is in `docs/grammar.md`.

### 3.1 Compilation units (unchanged from scratch-lang)
```
program hello, 0.1.0          # executable
lib     collections, 2.3.0    # static/dynamic library
module  geometry, 1.4.11      # source module
```
A unit has a header, `import`s, then a `{ ... }` body with namespaces, classes, records, extensions and statements.

### 3.2 Lexical
- Comments: `# to end of line`, `#{ ... }#` block.
- Statement terminator: `;`. (Smalltalk uses `.`, but bob uses `.` for qualification `core.io.out` and field access `p.x`.)
- Assignment: `:=`. Equality: `=`. **[Decided]** Not equal is Pascal's `<>`. Shifts are Pascal's word operators `shl` and `shr` (`x shl 2`), reserved words that bind like `*`. **[Decided 2026-11-27]** Bitwise operations are Pascal's words too: `and`, `or` and `xor` are logical on `bool` and bitwise on integers (`(flags and 0xFF) = 0`, `a xor b`). There are no `&`, `|`, `^`, `<<`, `>>`, `==`, `~=` or `??` operators, and `|` isn't used anywhere in the language (block parameters are bracketed, §3.5).
- Literals: `123`, `0x7F`, `0b1010`, `1_000_000`, `3.25`, `1e-9`, `"utf-8 string"`, `'é'` (unicode scalar / `char`), `true`, `false`, `nil`, array `[1, 2, 3]`.
- Suffix-typed literals **[Proposed; built, `grammar.md`]**: `10u8`, `3.0r32`. Otherwise literals are polymorphic and take their type from context, defaulting to `int32`/`real64`.
- String interpolation **[Decided and built 2026-11-29, P12-15]**: Swift's `"n = \(n), next \(n + 1)"`. Each value converts as `printString` does, and the whole string is one concatenation. Chosen over Python's `f"{x}"`: braces already mean blocks, so `{` inside a string would read two ways, and it needs no prefix. `\(` was an unknown escape before, so no existing string changed meaning. No format specifiers (width, precision) yet.

### 3.3 Declarations
```
x: int32;                 # explicit declaration (zero-initialised)
y: int32 := 4;            # explicit declaration + init
z := 4;                   # implicit declaration, type inferred (int32)
z := z + 1;               # assignment
```
A statement that begins with `identifier ':'` is an explicit declaration. Expressions never start with a keyword token, so this is unambiguous.

**[Decided]** Assigning to a name that isn't in scope declares it, and its type is inferred from the right-hand side. The variable is still statically typed: once inferred, its type is fixed (`z := "hi";` afterwards is a type error).

Rules that stop typos from silently creating variables:
- The right-hand side can't use the variable being declared (`cuont := cuont + 1;` is "undeclared identifier `cuont`").
- An implicit declaration can't shadow a field, parameter or outer local. That's an error, and you use an explicit declaration if you really mean it.
- A variable that is assigned but never read is a warning (an error under `--strict`). This catches `cuont := 5;`. **[Built 2026-12-30, P33-01 and P33-10, §13 "Phase 33 decisions"]** The warning is `sema.unusedLocal`, and the option is `bobc --warnings-as-errors`; there's no `--strict`.
- The inferred type must be unambiguous. Untyped literals take their default (`int32`, `real64`), and `nil` alone can't be inferred (`p: Foo? := nil;`).
- Fields, parameters and return types are always written explicitly. Inference is for locals only.

### 3.4 Message sends
Smalltalk precedence: unary > binary > keyword, with parentheses for grouping.
```
c count;                              # unary
a + b;                                # binary
d at: 3;                              # keyword, selector at:
d at: 3 put: v;                       # keyword, selector at:put:
f add: 3 num2: 5;                     # selector add:num2:
x := (p distanceTo: q) sqrt;
```
- **[Decided]** Unary sends bind tightest and apply only to the nearest operand, as in Smalltalk and like method calls in C-family languages. `4 + 5 toString` means `4 + (5 toString)`, so you write `(4 + 5) toString + " yes"`. `i < items count` means `i < (items count)`. There's no low-precedence "then send" operator.
- **[Decided]** A keyword token is an identifier *immediately* followed by `:` (no whitespace), as in Smalltalk. There's no `@` prefix on later keyword parts.
- Every send has an explicit receiver (`self foo: 1`). A statement can't start with a bare keyword, which keeps §3.3 unambiguous.
- **[Decided]** Binary operators use conventional precedence instead of Smalltalk's strict left-to-right order, so `2 + 3 * 4` = 14. The overall order is still unary > binary > keyword. Binary precedence, highest first:

  | Level | Operators |
  |---|---|
  | 1 | `*` `/` `%` `shl` `shr` |
  | 2 | `+` `-` |
  | 3 | `=` `<>` `<` `<=` `>` `>=` |
  | 4 | `and` |
  | 5 | `or` `xor` |

  `and`, `or` and `xor` keep one precedence whether they're logical or bitwise, so a mask test is parenthesised: `(x and mask) = 0`. Leaving the parentheses out is a type error (an integer `and` a bool), not a silent bug as in C.

  All levels are left-associative. User-defined binary selectors (for example `+` on `Point`) take the precedence of their operator. Binary selectors that aren't in the table bind at level 3.
- **[Decided]** No cascades for now (Smalltalk's `;` is our statement terminator). Repeat the receiver instead. A Dart-style `..` cascade could be added later without breaking existing code.

### 3.5 Control statements and blocks
**[Decided]** Control flow uses formal statements, not Smalltalk-style messages to blocks. The message forms were already compiler special cases in disguise, they forced awkward grammar rules, they had no natural `break`/`continue`, and they made `return` inside a branch a subtle non-local return. Practicality wins (§1).
```
if a > b {
    max := a;
} else if a = b {
    max := 0;
} else {
    max := b;
}

while i < 10 {
    i := i + 1;
}

for i in 1 to: 10 {            # intervals
    sum := sum + i;
}
for each in items { ... }      # arrays, sets, dictionary keys, string views...
for c in Color { ... }         # enums and subranges
for b: uint8 in bytes { ... }  # optional explicit type

loop {                         # infinite loop
    if done {
        break;
    }
    if skip {
        continue;
    }
}

case c of {                    # Pascal case, see 4.6
    Color red, Color green: { self go; }
    Color blue:             { self wait; }
} else {
    self stop;
}
```
- **Braces are always required**, even for a single statement, for every `if`/`else`/`while`/`for`/`loop` body and every `case` entry. There are no one-line forms. `else if` chains are allowed, and each branch has its own braces.
- Conditions are ordinary expressions with no surrounding parentheses (like Swift, Go and Rust). A block literal can't appear unparenthesised in a condition, because its `{` would be ambiguous with the body: write `if (items anySatisfy: { [e] e }) { … }`.
- `break` and `continue` apply to the innermost `while`/`for`/`loop`. Labelled breaks may come later.
- `for x in e` works on anything iterable (arrays, sets, dictionaries, strings' views, intervals `a to: b`, enum and subrange types) and compiles to a direct loop.
- Reserved words: `if else while for in loop break continue case`. `of` is recognised only after a `case` subject, so `array of: Part` still works.
- `return` inside a control statement returns from the enclosing message, as you'd expect.
- **[Decided 2026-12-24, after a trial from 2026-12-17, the user's call: D17, option B] `if` and `case` as expressions, one expression per arm** (Swift 5.9's rule).
  ```
  x := if c { a } else { b };
  label := case t of { Token number: { [n] "\(n)" }  Token open: { "(" } } else { "?" };
  ```
  - Where a value is expected, an `if` or `case` is an expression. Each arm is then exactly one expression in braces (no semicolon), and that expression is the arm's value. An arm with statements needs the statement form: assign in each arm, or `return`. `fail` may stand as an arm, since it leaves.
  - There's always a value: `if` needs `else` (an `else if` chain ends in `else`), and `case` needs `else` unless its labels cover every value (`sema.caseNotExhaustive`, as now). The arms' values have a common type, as `ifTrue:ifFalse:` required.
  - This isn't the last-expression rule D4 removed: a block is a function and answers through `return`; an expression arm isn't a function, it's one expression, and the braces show which form you're reading.
  - **Why it's small:** the syntax review wanted `case` as an expression to flatten window procedures, but under D4 a statement `case` whose arms `return` already does that. What's left is choosing a value inline, the job of `ifTrue:ifFalse:`.
  - **Consequence (option C, now taken with D17):** `ifTrue:`, `ifFalse:`, `ifTrue:ifFalse:` and `ifFalse:ifTrue:` leave the language, with fix-its to `if` statements and `if` expressions; D4's option-B error for `return` in their blocks goes with them, since the trap can't be written. `ifNil:`, `ifNotNil:` and `ifNil: default` stay: they unwrap fields (flow narrowing skips fields) and give an "or else" value, which `if` can't. **Built 2026-12-20 (P19-04c):** `sema.oldIfTrue` and `sema.oldNot` (`isFalse` replaces `not`), both with fix-its; the repository was converted with `bobc --fix`.
  - **Settled 2026-12-20 (the user's calls, P19-04):** an `if`/`case` expression may stand anywhere an expression may, but as an operand (`a + (if …)`, `(if …) foo`) it's parenthesised (a parse error with a fix-it otherwise). `bool`'s negation is spelled `isFalse`, replacing `not`: bob's unary messages follow their receiver, so `done not` reads backwards while `done isFalse` is a predicate like `isEmpty`; there's one spelling (no `isTrue`, which would just be the value itself). `not` becomes a migration error with a fix-it in 04c, and `c ifFalse: { … }` is fixed to `if c isFalse { … }`. Research consulted: words over symbols (Stefik & Siebert 2013), negation costs comprehension whatever its spelling (Clark & Chase 1972); nothing compares `not` with `isFalse`, so this is taste shaped by bob's word order.
  - Open: whether an `ifFailed { }` handler may likewise be a single expression (`x := f ifFailed { [e] 0 };`), with statements and `return` only to leave. **Decided 2026-12-17: yes (§3.5a, E1), and built (`sema.clauseValueAfterStatements`).**
  - Rejected: the last expression of each arm as its value (A, brings back the rule D4 removed); a `yield` keyword for an arm's value (C, Java 14; almost-`return` and a third way out of braces); no expressions, keeping `ifTrue:ifFalse:` (D, `{ return a; }` in every branch).

**What stays as messages.**
- **Blocks as values**: `{ [p1, p2] statements }`, with parameter types inferred from the expected block type or written explicitly (`{ [i: int32] … }`).
  **[Decided 2026-11-27]** Block parameters are a bracketed, comma-separated list at the start of the literal, written like a named tuple's parts (`[count: int32, name: string]`) and a message's `name:Type` parameters. This replaces Smalltalk's `{ :p1 :p2 | … }`: `|` carries C's bitwise-or history, and with bitwise operators now words (§3.2) the separator was its last use, so `|` is gone from the language. A block without parameters has no brackets (`{ x := 1; }`), and `{ [] … }` is an error. The old form is `parse.oldBlockParameters` with the new spelling. Trade-off accepted at the time: in a block *type* `[R]` was the result (`{ int32 [int32] }`), as in a message declaration, while in a block *literal* the leading brackets are the parameters. **Replaced 2026-11-29:** results are written `-> R` everywhere (§3.6), so a block type is `block { int32 -> int32 }` and inside braces brackets only ever mean a literal's parameters. A block literal whose first statement is an array literal still parenthesises it. Rejected: `in` (Swift), a new word such as `do`, nested braces `{ {e} … }` (ambiguous with a statement group holding `e`), and a separate parameter block `{ e } { … }` (looks like two blocks).
- **Block-taking library messages**: `items do: { [e] … }`, `collect:`, `select:`, `1 to: 10 do: { … }`. These are ordinary messages any class can implement. For built-in collections with a literal block, the compiler inlines them.
- **Value-producing conditionals**: `m := (a > b) ifTrue: { a } ifFalse: { b };` is an ordinary message on `bool`. **Replaced by `if` expressions (D17, 2026-12-17)**: `m := if a > b { a } else { b };`.
- **User-defined control abstractions**: error blocks (`onError:`), thread blocks (`fork`) and the like (§5.6).
- `whileTrue:` and `caseOf:` are no longer part of the language. `while` and `case` replace them.
- `return expr;` inside an inlined block (`ifTrue:`, `to:do:` …) returns from the enclosing message. Inside any other block it returns from that block, like a C++ lambda (§5.5, **[Decided 2026-11-30]**). There's no Smalltalk-style non-local `^`.

### 3.5a What braces mean: one page **[Summary 2026-12-17, after D4, D8.2, D16–D19]**
Every `{ … }` is one of four things, and the word in front of it says which.

| Kind | Written after | Examples | `return` | `fail` | `break`/`continue` | Gives a value by |
|---|---|---|---|---|---|---|
| **Message body** | `msg …` | `msg area -> int32 { … }` | leaves the message | the message fails (or goes to its `error` section) | only in its loops | `return x;` |
| **Block** (`ExecutableBlock`) | a selector part, `:=`, an argument | `items do: { [i] … }`, `f := { … }` | leaves the block | `sema.failInBlock` | only in its own loops | `return x;` (none: answers itself, D16) |
| **Statement body** | a keyword | `if`, `else`, `while`, `for`, `loop`, `case` entries, `unsafe`, `defer`, `error`, `pre`, `post`, `{ }` group | leaves the enclosing function (message or block) | as in the enclosing function | the enclosing loop | — (it's a statement) |
| **Expression arm** | `if`/`case` used as a value | `x := if c { a } else { b };` | — | may stand as the arm | — | being one expression (D17) |

Rules that follow:
- **A keyword (or bare word) before `{` is the language; a selector before `{` is a block** (D4, D8.2). So `if c { return; }` leaves the message, and a block never does.
- **`[x]` right after `{` binds names:** a block's parameters, or a value a statement hands its body (`case` payload, `error { [e] }`, `ifFailed { [e] }`).
- **Inlining never changes meaning.** A block the compiler runs in place still behaves as a function.
- **Nothing leaves through a block.** Its outputs are its result and its context (D18); whoever runs it decides what the result means (D19).

Exceptions, each with its reason:
1. **`defer`** can't leave at all (`sema.deferLeaves`): it runs while something else is already leaving.
2. **A guard** (`error { [e] }` inside `pre`/`post`) must leave on every path (`sema.guardMustLeave`): there's nothing to continue with.
3. **Compile-time code** (`@[compiletime] { }`, field initializers) has no message to leave: `return` is `sema.returnOutsideMessage`.
4. **`ifNil:` / `ifNotNil:` used as statements** take blocks, so a `return` in them can only end the block; that's an error with a fix-it to `if` (D4's option B, which now applies only to these, since the `ifTrue:` family is gone).

Found while writing this page, **decided 2026-12-17 (the user's call, with D17's trial)**:
- **E1 — the `ifFailed { }` clause was a hybrid.** It's a language form (a bare word before `{`), so by the table it's a statement body, yet D4 had its `return x` give the send's value instead of leaving the message. *Decided:* it obeys the table, with D17's arm rule. `x := f ifFailed { [e] 0 };` is an expression arm (the value); with statements it's a statement body and must leave (`return`, `fail`, or `break`/`continue` in a loop). That makes `return 51;` in it leave the message again, which is what `io.bob` wanted, and removes the `if more = nil { return 51; }` workaround. A recovery that needs statements to compute its value moves into a message or a local first.
- **E2 — `{ a }` read two ways.** As an expression arm it's the value `a`; as a block literal it would compute `a`, discard it and answer itself (D16). *Decided:* a block whose only statement is an expression with no effect is an error ("a block answers only through `return`: `{ return a; }`"), so `{ a }` only ever means a value.
- **E3 — `ifNil: default` vs `ifNil: { … }`.** The first takes a value, the second a block; both stay. No change, noted so it isn't mistaken for a hybrid. **Built 2026-12-20 (P19-01a):** `x ifNil: default` answers the unwrapped value or the default, evaluated only when `x` is nil (send kind `optionalOr`); during the migration (01a, dropped in 01c) `x ifNil: { a } ifNotNil: { [v] v }` got a fix-it to it. E1's `sema.clauseValueAfterStatements` is built too. Where the failing send is a statement by itself, its value is unused, so its clause may be statements that carry on, as for a send with no result (**kept 2026-12-20, the user's call**, so `File readText: f ifFailed { [e] why := e; };` needs no stand-in value).

### 3.6 Classes, records, extensions
```
class Man {
}

class Bob inherits Man implements Printable {
    public {
        x: int32;
        y: int32;
    }
    private {
        name: string;
    }

    msg toString: t:int32 isFat:bool -> string {     # selector toString:isFat:
        return "my name is " + name;
    }

    @[static] msg named: n:string -> Bob {           # class-side message
        b: Bob;
        b.name := n;      # field access; allowed only inside the class
        return b;
    }
}

record Point {
    x: uint32;
    y: uint32;
}

extends Point {
    msg plus: other:Point -> Point {
        return Point x: x + other.x y: y + other.y;
    }
}
```
- `extends T { … }` adds messages to an existing type, Swift-style (§4.8).
- Message declaration keeps the scratch-lang/plan form: `msg firstKeyword: p1:T1 kw2:T2 -> Ret`. The first keyword names the message; later parameter names *are* the keyword labels. Selector = `firstKeyword:kw2:`.
  **[Decided]** A later parameter can optionally rename itself with `label: name:Type`. The label goes into the selector, and the body uses the name:
  ```
  msg at: i:int64 put: value:T -> T { ... }     # selector at:put:, body uses i and value
  msg toString: t:int32 isFat:bool -> string    # compact form, still valid
  ```
  Parsing: after a keyword token in a message declaration, a second keyword token (`value:`) means "rename". A type name means "compact". Parameter names must be unique within a declaration.
- **Parenthesised parameter bindings and one bracket rule (D7).** **[Decided 2026-12-12, the user's call; built 2026-12-12, P19-05: `parse.oldParameter` and `parse.typeBrackets` with fix-its; the interface writer and bobimport write the new form; replaces the two forms above, so this section's older examples show the old spelling]** Every part of a declaration is `label: ( binding )`:
  ```
  msg firstOver: (limit: int32) among: (values: array of: int32)   # selector firstOver:among:
  msg toString: (t: int32) isFat: (bool)                           # (bool): the name is the label, isFat
  msg at: (address: uint64) put: (value: uint64) width: (int64)
  msg + (other: Point) -> Point
  msg count := (n: int64)
  ```
  - **Outside the parentheses is the selector**, always; inside is the parameter, spelled like a local (`name: Type`), or just a type when the name is the label. A binding starts with `name:` and a type never does, so it's unambiguous. Before, the same `x:` was a label or a name depending on what followed (46 of the repository's 129 multi-part declarations rename, 83 are compact; SR §1.2).
  - **The `)` ends the type**, so parameter types lose their brackets (`(values: array of: int32)`, not `values:[array of: int32]`; 49 declarations had them only for this; SR §1.3).
  - **One bracket rule for types:** brackets group a type message inside another type, as an argument (`array of: [Task of: int32]`, `by: [0 to: 3]`) or before `?` (`[array of: int32]?`), and nowhere else. Fields, locals, results, parameters and aliases write a type bare; a plain name never needs them (`FileOpen?`, not `[FileOpen]?`).
  - Call sites, block parameters (`{ [a: int32] … }`), block types and the Python bindings are unchanged.
  - **Migration:** the old forms are migration errors with fix-its; the repository is converted from the diagnostics, and the interface writer and bobimport write the new form.
  - **Rejected:** Objective-C's `at: (int64) i` (type before name, unlike every other declaration); always naming the parameter (`isFat: (isFat: bool)`); keeping the old form with better docs.
- **Result type: `-> T`.** **[Decided and built 2026-11-29; replaces `[T]`]**
  ```
  msg size -> int32 { … }
  msg + other:Point -> Point { … }
  msg names -> array of: string { … }              # a full type, spelled as for a local
  msg buf -> [pointer to: uint8]? { … }            # brackets only group
  msg pos -> tuple [int32, int32] { … }                  # several results: a tuple
  msg pair -> tuple [count: int32, name: string] { … }   # named tuple
  msg reset { … }                                  # no arrow, no result
  ```
  - The result follows the selector after `->`. It's a full `type`, the same spelling as a local's, and runs up to the body's `{` or the `;` of a bodiless message (protocol requirement, C import).
  - Brackets after `->` are only grouping or a tuple. Several results always need them (`-> tuple [int32, string]`, never `-> int32, string`).
  - Block types and C function types use the same arrow (§5.5, §6.6): `block { int32 -> int32 }`, `block { -> int32 }`, `cFunction { int32 -> int32 }`.
  - **Why.** `[ ]` had too many jobs: array literals, block parameters, grouping, tuples and results. Inside braces `[x]` was the parameters in a block literal but the result in a block type, and results nested as `[[pointer to: uint8]?]`. Now brackets never mark a result.
  - **Why `->`.** It reads as "returns" in C++11 trailing return types, Rust, Swift, Python and TypeScript, and before that in ML and Haskell. bob has no `->` in expressions (pointer fields use `q.id`), so it can't be read as C's member access. In expressions `-` followed by `>` is never valid today, so the new token breaks nothing.
  - **Rejected:** `^T` (it's Smalltalk's return statement, and bob already has `return`); keeping `[T]` and only dropping the redundant outer pair (doesn't fix the block-type collision).
  - **Migration:** the old `[T]` result is `parse.oldResultType`, showing the new spelling. The old form still parses into the same tree, and the diagnostic carries its exact range, so a rewrite can be driven by the parser. The interface writer and bobimport write the new form, so `.bobi` files and generated modules follow on their own. On 2026-11-29 every `.bob` file in the repository was converted from the parser's diagnostics, and the bob code inside the C++ tests and the docs by a checked text rewrite. A few deliberate old spellings remain: the old-form parser tests, the history notes in this document and `grammar.md`, and the syntax review.
- **Unit-level messages (D6).** **[Decided 2026-12-12, the user's call; built 2026-12-12, P19-03: `parse.unitExtends` and `parse.unitMessageStatic` with fix-its; the interface writer writes unit messages at unit level; bobimport needed no change, since it never wrote `extends <module>`]** A `msg` written directly at unit level (in a module, inside its `interface { }` or `implementation { }` section) is the unit's own message, class-side by nature, since there's no instance of a unit. This replaces the `extends <unit> { … }` wrapper and the compulsory `@[static]` on every program message (373 `@[static]` in the repository, most of them this case; SR §2).
  - Reached as now: `self greet: x` inside the unit, `geometry quadrantOf: p` from outside. `self` stays required: every send has a visible receiver, and unit messages aren't free functions.
  - They may sit anywhere among the unit's classes, records and constants. Namespaces still can't hold messages (`sema.invalidNamespace`). Attributes work as before (`@[extern: "C"]`, `@[noalloc]`, `@[compiletime]`, `unsafe msg`).
  - `extends <unit> { … }` and `@[static]` on a unit-level message become migration errors with fix-its, and the repository is converted from the diagnostics; the interface writer and bobimport write the new form. `extends Platform`, `extends` of any type, and `@[static]` on a class's messages are unchanged (class-side messages are phase 24).
  - **`main` is unchanged:** `msg main: args:array -> int32`, `msg main -> int32`, or the reflector form, always with its declared result and `return`. Rejected: an optional result defaulting to exit code 0, an exception to the "no result" rule (D16) that would save only a `return 0;`.
- **A send with no declared result answers the instance the message operates on (D16).** **[Decided 2026-12-12, the user's call; built 2026-12-21, P19-07]** `msg reset { … }` answers the object it was sent to, as in Smalltalk, and a class-side message answers its class (a class is an object too: `d := Counter hello;` gives what `Counter class` gives). Built-in sends follow the same rule (`ys := xs add: 3`). A block without `return` (D4, §5.5) answers itself, because calling a block is a send of `run`/`run:` to it (D18), so it's the same rule, not a second one.
  - **The type comes from the call site:** the send's value has the receiver's static type, so `(shape moveBy: 3) area` works on a `Circle`, and `b run: 1` for a `b: block { int32 }` has type `block { int32 }`. No "Self" type and no recursive block types are needed.
  - **Free at run time:** the caller already holds the receiver, so the callee returns nothing and the caller uses its own reference. A send used as a statement costs what it did before; a kept value costs the one retain that copying a variable does.
  - **No instance, no value** (`sema.noInstance`): a unit's own messages (a program or module isn't an object at run time) and built-in names that aren't classes (`Console printLine:`) can only be used as statements.
  - **Exceptions, which still answer nothing:** C imports and exports (`@[extern: "C"]`), `@[interrupt]` and `@[deferred]` messages, `init` and `destroy` (nothing sends them). `@[async]` messages still answer a `Task`, and `{ … } start` a bare `Task`.
  - **Settled when building:** using the value of an in-place block (`o ifNil: { … } ifNotNil: { … }`) that has no `return` would mean building a block object only to hand it back, so it's a compile error; record messages answer the copy that was `self` until `@[mutating]` (phase 23) says otherwise. Without cascades (§3.4), chaining keyword sends needs parentheses, so the main gain is uniformity rather than chaining.
- **Tuples (D1).** **[Decided 2026-12-11]** The type is already `tuple [int32, string]` / `tuple [count: int32, name: string]` (above).
  ```
  msg pos -> tuple [int32, int32] { return [x, y]; }                  # unnamed: a tuple because one is expected
  msg pair -> tuple [count: int32, name: string] { return [count: n, name: s]; }
  [x, y] := self pos;                                            # destructuring: new names declared, existing assigned
  [count: n, name: _] := self pair;                              # by label, in declaration order; _ skips
  for [key, value] in pairs { … }
  p := self pair; p.count := p.count + 1;                        # named elements read and assign like record fields
  ```
  - **Literal: brackets, shaped like the type.** Named elements (`[count: 3, name: "x"]`) are always a tuple: a keyword can't start an expression, so it's never an array. Unnamed brackets are a tuple only where a tuple is expected (a `return`, a typed declaration, an argument, a field, a store); anywhere else they're an array literal. Mixed elements with no tuple expected are `sema.typeMismatch`, with a hint to declare the type or name the elements: the element types never quietly choose between array and tuple. (TypeScript has the same rule and C++'s `return {a, b};` is the same idea.)
  - **Destructuring** is a bracketed assignment target, also in `for`. Each name follows the `:=` rule (unknown: declared; known: assigned); `_` skips an element. Labels are checked, not reordered: out of declaration order is `sema.typeMismatch` naming the order (Swift removed label reordering as confusing). An unnamed pattern destructures a named tuple by position. In a block, `[`…`]` followed by `:=` is a statement, not the block's parameters.
  - **Element access:** `.name` for named elements, readable and assignable like a record field. No positional access (`.0`) for now: unnamed tuples are destructured, and a tuple that lives long enough to be read piecemeal should name its elements. Adding `.0` later breaks nothing.
  - **Identity:** structural; labels are part of the type. A named tuple converts to the unnamed one with the same elements, not back, except that a literal takes its labels from the expected type. `=`, `printString` and hashing work when every element allows them; elements may be references (with reference-counting glue), unlike records. Multiple results are just a tuple result. C interop stays records-only.
  - **Rejected:** parentheses `(3, "x")` (the values would no longer look like their types); a constructor message; requiring labels on every literal; inferring a tuple from mixed element types; positional access in v1.
- `#p.x := 100;` from the plan becomes `p.x := 100;`. Records allow direct field access. Classes only allow it from inside the class (outside, you go through accessor messages, which the compiler synthesises and inlines).

### 3.7 Attributes
`@[flag, flag: value]` before a declaration, as in scratch-lang. Initial set: `static`, `compiletime`, `constant`, `inline`, `final`, `protocol`, `alias`, `escaping`, `volatile`, `packed`, `align: n`, `reflect: level`, `overflow: mode`, `extern: "C"`, `symbol: "name"` (§6.6), `unsafe`.
Attributes can attach to declarations (module, class, record, message, field, variable), to a `{ }` statement block, or to a parenthesised expression `@[...] ( expr )`. Where several apply, the innermost wins.

**[Decided and built 2026-11-29, P12-14, from the syntax review] One spelling.** The grammar still accepts stacked groups in any order. The canonical form is:
- one group per declaration, in a fixed order: role, C interop, storage, layout, then checking switches (`@[static, noalloc]`);
- `if` / `while` conditions without wrapping parentheses.

The order is the one interfaces are written in. `bobc --lint` reports departures and `--lint=fix` rewrites them; the order and codes are in `docs/tooling.md` "Lint". It's a lint, not a grammar rule, so existing code keeps compiling.

### 3.8 Example program
```
program hello, 0.1.0
import core.io;
{
    class Counter {
        private { count: int64; }
        msg increment { count := count + 1; }
        msg count -> int64 { return count; }
    }

    msg main: args:array -> int32 {
        c: Counter;
        for i in 1 to: 10 {
            c increment;
        }
        if c count > 5 {
            io out println: "big";
        }
        return 0;
    }
}
```

---

## 4. Type system

### 4.1 Primitives
`bool`, `int8 … int128`, `uint8 … uint128`, `real32`, `real64`, `char` (Unicode scalar value, 32-bit, always valid), `byte` (= `uint8`), `intptr`/`uintptr` (pointer-sized).
- Same layout as C. They are not objects and have no header, but they accept messages: `3 + 4`, `x abs`, `x max: y`, `n printString`.
- Messages on primitives are *intrinsics* (inline LLVM instructions) or direct calls into the runtime. They never go through dynamic dispatch.
- **[Decided]** Integer overflow traps by default (Swift model). The compiler removes the check wherever it can prove no overflow is possible.
  - Explicit messages, always available whatever the mode: `a wrapAdd: b` (two's complement), `a satAdd: b` (clamp), `a checkedAdd: b` (returns `T?`, `nil` on overflow). The same exists for sub/mul.
  - `@[overflow: trap | wrap | saturate]` changes how `+ - *`, `negated` and `shl` behave. It can attach to a module, a class or record, a message, a `{ }` statement block, or a single parenthesised expression. The innermost attribute wins.
    ```
    @[overflow: wrap] module kernel.mm, 0.1.0 { ... }
    h := @[overflow: wrap] (h * 31 + c);
    @[overflow: trap] msg allocSize: n:uint64 -> uint64 { return n * 16; }
    ```
  - Division by zero always traps, in every mode. Signed `MIN / -1` traps under `trap`, gives `MIN` under `wrap`, and gives `MAX` under `saturate`.
- No implicit narrowing. Widening int→int is implicit only when lossless. int↔real conversion is always explicit (`x asReal64`).

### 4.2 Records (value types)
- Plain data with C-compatible layout (`@[packed]`, `@[align:]` available). Stack or inline storage. No header, no refcount.
- Fields are laid out exactly in declaration order (C rules), so a record can match any C struct.
- **[Decided]** There are two ways to reuse a record, and both are allowed:
  1. **Inheritance, as a layout prefix.** `record B inherits A` places all of A's fields first, then B's own fields. B gets A's fields and messages (`p.kind`). Messages on records are always static: there's no overriding and no vtable.
     ```
     record PacketHeader { kind: uint16; len: uint16; }
     record TcpPacket inherits PacketHeader {
         srcPort: uint16;
         dstPort: uint16;
     }
     # layout: [kind, len, srcPort, dstPort]
     p.kind := 6;
     ```
     A `B` converts to an `A` only by reference, where an `A` reference or pointer is expected. A by-value conversion would silently drop B's fields (C++ slicing), so it has to be explicit: `p asBase`.
  2. **Embedding, for any layout position.** When the C layout puts the shared part somewhere other than first, embed it as a field:
     ```
     record TcpPacketTrailer {
         srcPort: uint16;
         dstPort: uint16;
         hdr: PacketHeader;      # wherever the C layout requires
     }
     p.hdr.kind := 6;
     ```
     Later option (not committed): Go-style promoted access, so `p.kind` resolves to `p.hdr.kind` when it's unambiguous. Pure syntax sugar that doesn't affect layout.
- **[Decided 2026-11-28]** A record declaration holds fields only. Messages come from `extends` (§4.8) and are always statically dispatched.

### 4.3 Classes (reference types)
- Objects with a header (§6.2): on the heap by default, on the stack when they provably don't escape (§4.3a). Single inheritance (`inherits`), plus any number of `@[protocol]` classes (`implements`).
- **[Decided]** A concrete class can only be subclassed inside its own module. That gives the compiler complete class-hierarchy knowledge, which is what makes most sends static (§5). A class marked `@[open]` is the exception (phase 28, §5.4). Extension across modules goes through protocols (§4.4). See §5.4 for the full rationale.
- **Private messages [decided 2026-11-28, to be built with §10.4 stage 4].** A message declared in the class's `private { }` section can only be sent to `self` or `super` (Ruby's definition: it's about the receiver, not where the code sits). **Changed 2026-12-27 (P27-01): the class that declares it can send it to any instance, as for private fields; only subclasses are held to `self`, and everyone for a `@[shareable]` class.** Any other send is `sema.privateMessage`.
  - Subclasses can send it to `self`, since that's the same object, so there's no separate `protected`.
  - An override of a private message stays private. Overriding a public message with a private one is an error, because base-typed callers rely on it.
  - It can't fulfil a protocol requirement.
  - Extensions in the same unit are the class's own messages, so they can use it. Extensions of imported classes can't, even with `extensionsInside` (they see only public fields too).
  - An exported class's private messages are written to its interface marked `@[private]`. Importers need them for the vtable layout, but can't send them. Like private fields, their types must be interface types.
  - Reflection doesn't list them, and `perform:` can't reach them.
  - A private class-side message can be sent only from the class's own code, including subclasses.
  - `msg` outside a section stays public. **Built.**
- Non-optional class references are never `nil`. Optional: `Foo?`. `nil` is only assignable to optionals. Unwrap with messages: `x ifNotNil: { [v] ... }`, `x ifNil: { ... }`, `x ifNil: default`.
- **Flow narrowing [Decided and built 2026-11-29, P12-12, from the syntax review].**
  - After `x <> nil`, or an exit on `x = nil`, a read of an optional local or parameter is its value: `while cursor <> nil { … cursor := cursor next; }` without an `ifNotNil:` inside.
  - There's no new syntax. Kotlin's smart casts and TypeScript's narrowing are the precedents.
  - The rules keep it sound rather than clever:
    - fields and `@[weak]` locals are never narrowed;
    - a loop, or a send with block arguments, drops whatever it assigns;
    - a block that runs as its own function sees only narrowed parameters, and a local it assigns is never narrowed again;
    - a local whose address is taken is never narrowed.
  - Rejected: an `if let`-style binding form (`if node := cursor { … }`), which is new syntax for what inference can do.
  - Rules in `docs/semantics.md` "Flow narrowing".

### 4.3a Creating objects **[Decided and built 2026-11-27, replaces `Name new`]**
There is no `new` message. Objects are created by declaring them or by naming fields:
```
p: Point;                        # every field from its initializer (or default)
q := Point x: 4 y: 7;            # constructor message built from field names
a := Account owner: alice;       # `balance` keeps its initializer
r := q copy;                     # a shallow copy (then `init`); always on the heap
```
- **Construction order:** allocate, then set the fields passed as arguments, then run the field initializers of the rest (superclass fields first), then send `init`. When `init` returns, the object is complete.
- **Constructor messages** are generated from the class's **public** fields. You can pass any of them, in declaration order, and the ones left out keep their initializer or default. A non-optional class field with no initializer is default-constructed when its class can be (as for `p: Point;`). It's *required*, and must be passed, when its class can't be: a protocol, a class with required fields of its own, or a class that would contain itself. Leaving a required field out is a compile error, and a *private* required field is an error at its declaration. Private fields are set only by their initializers or by `init`, so they can hold invariants.
- **`init`** takes no arguments and may be declared once per class. Every class's `init` runs automatically, superclass first, the way field initializers chain. It isn't an override, and there's no `super init` to forget. It establishes invariants and derived state, or traps.
- **Construction that can fail**, returns an existing or cached object, picks a subclass, or yields a protocol type stays an ordinary `@[static]` message (`Point parse: s` → `Point?`).
- **`copy`** is generated for every class: a new object with the same field values (references are shared, not deep-copied), then `init`. For records, assignment already copies.
- **The bare class name** in an expression is still the class itself (`Point x: 1`, `Color red`, later `p class`). `p := Point` does not create an instance; `p: Point;` does.
- **Protocols** can't be constructed. Records keep their generated `Point x: 1 y: 2` constructor (all fields, in order).

**Where objects live.** This is separate from value vs reference semantics, which doesn't change:
- Primitives and records are values (stack, or inline in whatever contains them). Records keep C layout and copy on assignment.
- Class instances are references, on the heap by default. When the compiler proves an object doesn't outlive the message that creates it (escape analysis), it puts the object on the stack with no reference counting and frees it at the end of its scope. Parameters are borrowed and the hierarchy is closed, so each message has a summary of which parameters it stores, returns or captures.
- `@[stack]` on a declaration *requires* stack placement. If the object escapes, that's a compile error naming where. `@[heap]` keeps an object off the stack (for example, to keep a large object out of a kernel stack). It applies to declarations that create an object (`x: C;`, `x := C f: …`); `copy` and other message results are built inside the message, so they live on the heap.

**Readable fields [decided and built 2026-12-27, P27-02].** `readable { }` is a third section, for fields anyone reads and only the class changes. A section rather than an attribute, because sections already set visibility. Details in `semantics.md`, "Readable fields".

### 4.4 Protocols: `@[protocol] class` **[Decided]**
There's no separate `protocol` keyword. A protocol is a class marked `@[protocol]`:
```
@[protocol] class Shape {
    msg area -> real64;                      # no body: required, every implementer provides it
    msg describe -> string {                 # body: default implementation
        return "shape with area " + self area printString;
    }
}

class Circle implements Shape, Printable {  # any module may do this
    private { r: real64; }
    msg area -> real64 { return 3.14159 * r * r; }
}
```
Rules:
- No fields: a `@[protocol]` class can't have `public`/`private` blocks, and it can't be constructed. Because there's no state, implementing several protocols has none of the diamond or layout problems of multiple inheritance.
- A message declared with `;` instead of a body is *required*. A message with a body is a *default* that implementers may override. Default bodies can only use `self` sends, since there are no fields.
- Classes conform with `implements` (any number, from any module). They can also conform retroactively through an `extends` block (`extends Counter implements Printable { ... }`), but only in the class's own module, where its witness tables are built (§4.8).
- A `@[protocol]` class can `inherits` another `@[protocol]` class to refine it. It can't inherit a concrete class.
- A value whose static type is a protocol is a reference to a conforming class instance. Sends through it are Tier 2 (itable dispatch since phase 8, §5.3). When the concrete type is known, sends stay static.
- **[Decided]** Records can't implement protocols. Records are strictly for data (§4.2).

### 4.5 Built-in first-class types
`string`, `array`, `dictionary`, `hashtable`, `set`, `slice` (bounds-checked view), tuples, blocks.

**[Decided, brought up to date 2026-12-29]** Element types are inferred where a value shows them, and can always be written. There are no angle brackets in bob source. `semantics.md` § Containers has the rules.
| Type | Written | Keys | Bare, as `x: array;` |
|---|---|---|---|
| `array` | `array of: T` | integer index | inferred |
| `dictionary` | `dictionary of: V` | always `string` | inferred |
| `hashtable` | `hashtable keys: K values: V` | `K` | both inferred |
| `set` | `set of: T` | — | inferred (stored as a bitmask when the element type is an enum, §4.6) |

Either way every container has one concrete element type, known at compile time:
```
a := [1, 2, 3];              # from the literal → int32
b: array;                    # from the first thing stored
b add: "hi";                 #   → string
c: array of: string;         # written; needed when nothing is ever stored

msg sum: (nums: array of: int32) -> int64 {   # a parameter always writes it
    total: int64 := 0;
    for n in nums { total := total + n; }
    return total;
}

msg names -> array { return ["Ada"]; }        # a result: written, or from what's returned

class Inventory {
    private { items: array; }                 # a field: written, or from the class's own messages
    msg add: (p: Part) { items add: p; }      #   → Part
}
```
A bare `(nums: array)` parameter was meant to give a version of the message for each element type. That was never built, and the generics below took its place: `generic [T: type] { extends array of: T { … } }` adds messages to arrays of any type.

**[Decided]** The compiler chooses the representation from the element type:
- **One element type**: raw contiguous storage (`[1, 2, 3]` is 3 × 4 bytes). No tags, boxing or dispatch. Values that convert to one type share it (`[1, 2.5]` is `real64`).
- **All classes that share a superclass or protocol**: the element type is that class or protocol, stored as references with protocol dispatch.
- **Mixed otherwise** is a compile error (`sema.mixedElementTypes`). **[Decided 2026-11-27]** Inferred closed unions (`[7, "x", 1.5]` → `int32 | string | real64`, narrowed with `case` or `ifKindOf:do:`) were built in phase 5 and removed: the type appeared without being asked for and couldn't be written down, and every value-handling feature (ARC, printing, layout, `meta`, interfaces, constants) had to special-case it, for little real use. Mixed data goes through a protocol; if dynamic data such as JSON becomes a real need, it gets a deliberate type (for example a `JsonValue` class hierarchy). An untagged C-style union for hardware overlays is a separate, `unsafe` systems feature (§6.4).

**[Decided]** The element type has to be written on a parameter, and where inference can't decide (a container nothing is stored in, a field only filled from outside the module). Anywhere else it's optional:
```
items: array of: Part;
d: dictionary of: int32;
h: hashtable keys: int32 values: Part;
```
- **[Decided 2026-12-26, built and kept 2026-12-28]** Users can write **generic classes and extensions**, in a block that names the blanks. `bob-proposal-generics.md` has the decisions (GN1–GN13), `semantics.md` § Generics the rules, and `generics.md` how it works and how it compares with C++, Swift and Rust.
    ```
    generic [T: type, size: int32] {
        requires T { msg < (other: T) -> bool; }
        class SortedBuffer { … }
    }
    b: SortedBuffer of: [Packet, 64];
    ```
  - **Why.** Kernels, drivers and ordinary programs need their own containers: ring buffers, slab pools, vectors with predicates. The alternatives are duplicated code, protocols (dynamic dispatch, and impossible for records) or raw pointers (giving up memory safety).
  - **What it replaces.** Until 2026-12-26 this section said there would be no generic syntax, and planned type-returning compile-time messages (Zig-style, `@[compiletime] msg RingBuffer of: T:type -> type`) for containers. It also planned a version of `msg sum: nums:array` for each element type. Neither was built.
  - **The non-goal stands:** C++'s templates grew into a second, accidental programming language. So:
    1. A block holds only `requires`, classes, records, enums and `extends`. Nothing in it can branch on what `T` is.
    2. Blanks are types, or constants of a stated type (whole numbers, `bool`, enums).
    3. What `T` must have is a list of messages in `requires`, and any type that has them fits. The old plan asked for a protocol, which would have left out numbers and records. The block's code is checked where it's *defined*, so its errors are there and not at each use.
    4. No specialisation, and no choosing between blocks by type. A type that doesn't fit is always an error, never a silent fallback (no SFINAE).
    5. Compile time only. Each set of types is one ordinary class in the whole program, with a stable name, and a running program can't make new ones.
    6. No standalone generic messages: a message belongs to a class or an `extends`.
    7. General compile-time code generation (`compiler` synthesising code, §8.1) stays a separate, explicitly invoked tool.
  - **What generics aren't needed for:** built-in containers infer their element types (above); `Foo?` is the optional; protocols give polymorphism over classes; error sections take the place of a `Result<T, E>` type (§5.6).
- **[Decided 2026-12-29, user; built the same day, P32-01] A type in an expression goes in parentheses:** `(Box of: string) v: "x"`. One rule: a type message in parentheses means exactly what an `@[alias]` for that type means, for generic types and bob's own. Without them, `Box of: string v: "x"` would read as one message `of:v:`, so it stays an error, with a fix-it that adds them.

### 4.6 Enums
**[Decided]** Enums are named integer constants with an optional storage type, written like a declaration:
```
enum Color { red; green; blue; }                         # storage int32, values 0, 1, 2

enum PciClass : uint8 {                                  # explicit storage type
    storage := 0x01;
    network := 0x02;
    display := 0x03;
}

c := Color red;                    # an enumerator is a unary message to the enum type
k: PciClass := PciClass network;
```
- The default storage type is `int32` (matches C). Values count up from 0 or from the previous explicit value. Duplicate values are an error.
- Enumerators are always qualified (`Color red`). They don't leak into the surrounding namespace, so two enums can both define `red`.
- An enum is its own type, with **no implicit conversion** to or from integers:
  ```
  c value                    # storage-type integer
  Color fromValue: 2         # Color?, nil if not a member (the checked path for raw hardware bits)
  c name                     # "red"; the string is only emitted if used at runtime
  Color meta members         # compile-time list of members (§8.3)
  ```
  Equality and ordering (`=`, `<`) compare values within the same enum type only.
- No data attached to enumerators (Swift/Rust-style payloads). There are no sum types; a protocol with one class per case covers them (§4.5). **[Changed 2026-12-09, built in phase 13]** An enum's members can carry payloads, `enum Token { number: int64; open; }` (`semantics.md`, "Payload enums").

**[Decided] Pascal-style ordinal features.** Enums are *ordinal types*, a finite, ordered set of members, and the language builds on that:

| Feature | bob | Notes |
|---|---|---|
| Position | `c ordinal` | 0 … `count - 1`. Differs from `value` when explicit values are sparse |
| Next / previous | `c succ`, `c pred` | Stepping past `last`/`first` traps (consistent with overflow, §4.1) |
| Bounds | `Color first`, `Color last`, `Color count` | Compile-time constants |
| Iteration | `for c in Color { ... }`, `for c in Color red to: Color blue { ... }`; also `Color do: { [c] ... };` | Direct loop |
| Sets | `s: set of: Color := [Color red, Color blue];` | See below |
| Enum-indexed arrays | `names: array of: string by: Color;`, `names at: Color red` | See below |
| Branching | `case x of { ... } else { ... }` with Pascal-style labels | See below |

**Sets of enums replace flags.** There's no `@[flags]` attribute. A `set` whose element type is an enum is always stored as a bitmask, with bit *n* = the member whose value is *n*. The storage width is the smallest of 8/16/32/64 bits that holds the largest value, or the enum's storage type if that's wider, so it's C-compatible.
```
enum Perm : uint32 { read; write; exec; }           # values 0, 1, 2 = bit positions
p: set of: Perm := [Perm read, Perm write];          # mask 0b011
if p includes: Perm write {
    ...
}
p := p + [Perm exec];                                # union
p := p - [Perm write];                               # difference
q := p * other;                                      # intersection
reg := p value;                                      # raw mask for a register
p := (set of: Perm) fromValue: reg;                  # checked: unknown bits → nil
```
Porting a C header means writing bit *positions* (`exec := 2;`), not masks (`0x4`).

**Enum-indexed arrays.** `array of: T by: SomeEnum` has exactly `SomeEnum count` elements, stored inline (fixed size, no heap), and `at:`/`at:put:` take the enum. Indexing can't go out of range, so there's no bounds check. Typical use is per-state and per-opcode tables in drivers:
```
handlers: array of: Handler by: Opcode;
(handlers at: op) run;
```

**`case` statement (Pascal `case`).** **[Decided]** This is the general branch for enums and integers. It's a statement, `case <subject> of { entries } [else { … }]`, always compiled to a jump table or compare chain. Each entry is a *label list, then `:`, then a braced body*. Labels can be members, constants, or ranges (`(1 to: 9)`). Without `else`, every member must be covered (a compile error otherwise, so adding a member later finds every `case` that needs updating). Labels must not overlap.
```
case c of {
    Color red, Color green: { self go; }
    Color blue:             { self wait; }
}

case n of {
    0:         { ... }
    (1 to: 9): { ... }
} else {
    ...
}
```
Parsing: the lexer's keyword token on the last label (`green:`) is split back into the label and the colon. That's unambiguous, because a case entry can't be an ordinary statement.

### 4.7 Subranges and named types **[Decided]**
A subrange is a contiguous slice of an integer or enum type, checked when values are assigned into it (Pascal).
```
type Percent := 0 to: 100;                  # storage = smallest int that fits (uint8)
type Port : uint16 := 1 to: 65535;          # explicit storage type, same `:` as enums
type Weekday := Day mon to: Day fri;        # enum subrange

pct: 0 to: 100;                             # inline in a type position, unnamed
sector: array of: uint8 by: [0 to: 511];    # fixed-size, index type 0..511
```
- `type Name := <type>;` names a type. `lo to: hi` in a type position is a compile-time message yielding a subrange type. Bounds must be compile-time constants.
- **Out is free.** A subrange value converts implicitly to its base type (always valid).
- **In is checked.** Constants are checked at compile time (`pct := 150;` is an error). Values proven in range need no check. Everything else traps at runtime (consistent with overflow, §4.1). `Percent fromValue: x` returns `Percent?` for a non-trapping check.
- **Arithmetic is done in the base type.** `pct + 1` is `uint8`, with the normal overflow rules. Assigning back into a `Percent` is checked. There's no range-arithmetic type algebra (unlike Ada).
- **Inference keeps the subrange.** `x := pct;` gives a `Percent`. `x := pct + 1;` gives a `uint8`.
- **Arrays indexed by a subrange** (`array of: T by: [lo to: hi]`) are fixed-size and stored inline. `at:` takes the subrange type, so there's no bounds check. This covers most fixed-capacity kernel buffers.
- **Enum subranges** support the ordinal messages (`succ`, `first`, `last`, `do:`). `case` on a subrange only has to cover the range.
- `meta` exposes `first`, `last` and `size`.
- **Out of scope:** non-contiguous ranges, `real` subranges, runtime-computed bounds.

**[Decided] Grouping in type positions uses `[ ]` only.** With one entry it groups, and with several it forms a tuple. Parentheses aren't allowed in type positions (`by: (0 to: 511)` is an error suggesting `[0 to: 511]`), so types and values look different at a glance:
```
grid: array of: [array of: real32 by: [0 to: 7]] by: [0 to: 7];
msg pos -> tuple [int32, int32] { ... }    # tuple
msg buf -> [pointer to: T]? { ... }  # single entry = just grouping
```
In expressions, `[ ... ]` is still an array literal: `r := [0 to: 511];` is an array holding one interval.

**[Decided] Named types are distinct by default; `@[alias]` opts out.**
```
type PhysAddr := uint64;            # distinct
type VirtAddr := uint64;            # distinct
@[alias] type Handle := uint64;     # alias, interchangeable with uint64 (C-header translation)

self mapPage: virt to: phys;        # swapping VirtAddr and PhysAddr arguments is a compile error
```
- A distinct type has the same storage, operators and messages as its base. Operators work between values of the *same* distinct type and give that type (`p + q` is a `PhysAddr`). Untyped literals adopt the type (`phys + 4096`).
- Mixing with the base type or another distinct type needs an explicit conversion: `p value` (to the base) and `PhysAddr fromValue: n`. `fromValue:` returns `T` when every base value is valid (plain distinct types) and `T?` when not (enums, subranges).
- `extends PhysAddr { ... }` can add messages to a distinct type (statically dispatched, like primitives). Aliases can't be extended separately, because they *are* the base type.
- Subranges are the exception to "distinct": a subrange still converts implicitly *out* to its base (see above), because it's a checked subset of the base, not a separate unit of meaning. `type` of a record or class makes a distinct type with the same layout or behaviour.

### 4.8 Extensions **[Decided and built 2026-11-28]**
`extends T { … }` adds messages to a type after it's declared, as Swift extensions do:
```
extends Size   { msg area -> int32 { return w * h; } }          # a record: fields by name
extends string { msg shout -> string { return self + "!"; } }   # self is the value
extends int32  { msg squared -> int32 { return self * self; } }
extends Suit   { msg isRed -> bool { return self = Suit hearts or self = Suit diamonds; } }
extends Meters { @[static] msg zero -> Meters { return Meters fromValue: 0; } }
extends Counter { msg bumpTwice { self bump; self bump; } }    # a class of an imported module

"hi" shout;   (Size w: 3 h: 4) area;   Meters zero;
```
- **Targets:**
  - classes (this unit's or an imported module's);
  - records, enums, and distinct types and subranges;
  - `bool`, the number types, `char` and `string`.
  
  Containers, optionals, pointers, blocks and the built-in objects (`Console`, `File`, `Task` …) can't be extended (`sema.cannotExtend`). An alias extends the type it names.
- **Contents:** instance messages and `@[static]` class-side messages.
  - Extensions add no fields.
  - They add no `init`, and no binary operators (those are built in).
  - They can't be C functions or interrupt handlers.
- **No replacing.** A selector the type already understands is rejected (`sema.extensionClash`). That covers:
  - its own messages and field accessors;
  - built-ins such as `isEmpty`, `asInt64`, `value`, `printString`;
  - the record or class constructor.
  
  Two extensions adding the same selector to the same type are `sema.redeclared`.
- **`self`:**
  - In a record extension, `self` is a copy. Fields are read by bare name but can't be assigned (`sema.assignToReadOnly`), so a message answers a new value instead. **[Built 2026-12-26, P23-01a]** A `@[mutating]` message changes the receiver where it's stored (semantics.md, "Messages that change a value"); with no result it answers the updated value (D16, decided with the phase 23 plan). **[Built 2026-12-26, P23-01b]** Through an accessor it reads, changes and sends the setter (a public field changes in place), for `add:` and its kind too; a value type can have setters.
  - In an imported class's extension, bare names reach the class's public fields.
- **Dispatch.** Added messages are always direct calls (tier 1), so they never affect the closed-hierarchy analysis (§5.4). A subclass understands its superclass's extension messages.
- **A class of the same unit** takes its extensions as its own messages, so they can override, use private fields, and add protocol conformance (`extends Point implements Describable`). An imported class can't gain a protocol from another module, because its witness tables are built in its own module.
- **Visibility.** An extension in a module's `interface` section is written to the `.bobi` file and reaches every importer. One in `implementation` stays private to the module. An exported extension's messages may only use interface types.

---

## 5. Message resolution and dispatch

The central idea: syntactically every operation is a send, and semantically the compiler picks the cheapest correct implementation.

### 5.1 Resolution tiers (decided per send site, at compile time)
| Tier | When | Lowered to |
|---|---|---|
| 0 Intrinsic | Receiver is a primitive, or a built-in with an intrinsic selector (`array at:`, `bool ifTrue:ifFalse:` and collection `do:` with literal blocks) | Inline LLVM IR (`add nsw`, `icmp`, branch, bounds-checked GEP) |
| 1 Static | Receiver static type is a record; or class message (`@[static]`); or class-hierarchy analysis shows exactly one implementation reachable in the module's closed hierarchy; or the exact dynamic type is known (just constructed, flow analysis) | Direct call, candidate for inlining |
| 1v Vtable | Receiver static type is a class and several overrides are reachable in its closed hierarchy (§5.4) | One indexed load from the class's vtable + indirect call |
| 2 Protocol | Receiver static type is a `@[protocol]` class | itable: the class's witness table for the protocol, then a slot (phase 8, `docs/proposals.md` §2) |
| 3 Dynamic | Reflection `perform:`; dynamically loaded library | `bob_msgSend(self, sel, args...)` |

The compiler emits a diagnostic note option (`--explain-dispatch`) that reports which tier each send got. That's how you can confirm the "resolve everything it can" goal is being met.

Type checking always happens. A send is a compile error if the static type can't respond to the selector, even when the send will be dynamically dispatched. Tier 2 changes *how* we dispatch, not *whether* it's valid.

### 5.2 Runtime objects for dispatch
- **Selector (SEL)**: pointer to a uniqued, interned selector record (`"toString:isFat:"` + hash). The runtime uniques selectors at image/library load. Within a statically linked program, uniquing happens at link time via COMDAT sections.
- **Class object**: `isa` (metaclass), `super`, name, instance size, ivar layout (for ARC and reflection), method list (`SEL → IMP + type signature`), protocol list, per-class method cache, reflection metadata and reflection level.
- **Object header** first word is the class pointer, so `msgSend` needs only one load to find the cache.

### 5.3 `bob_msgSend`
**[Phase 8]** Protocol sends no longer use it: they go through read-only itables (witness tables per class and protocol, found by `bobWitness`; `docs/proposals.md` §2), so dispatch has no mutable state and is safe in interrupt handlers and on several cores. `bob_msgSend` remains for reflection (`perform:`) and dynamically loaded code.

Modelled on `objc_msgSend` (see the zhengdong.me article):
1. `self` in RCX, `sel` in RDX (Win64 ABI). Other args stay untouched in registers/stack.
2. Load `isa` from `[self]`, then the cache from `isa`.
3. Hash `sel & mask`, probe the open-addressed cache. On a hit, `jmp imp` (tail jump, so arguments pass through unmodified).
4. On a miss, save argument registers and call the C++ slow path: walk the method lists up the superclass chain, fill the cache, restore registers, `jmp imp`.
5. If no method is found: call `doesNotUnderstand:` if defined, else a runtime fatal error. This can only happen through reflection or stale dynamic libraries, because static typing rules it out otherwise.

Written in MASM (`src/runtime/platform/win64/msgSend.asm`, CMake `enable_language(ASM_MASM)`). scratch-lang already has an `.asm` file for memcpy. Variants: `bob_msgSend` and `bob_msgSendSuper`. Struct returns go through a hidden pointer arg on Win64, so no `_stret` variant is needed.

**[Ports, 2026-12-29 and 2026-12-30]** The same algorithm is written once more for each system: `platform/linux/msgSend.S` (LX-05; `self` in RDI and the selector in RSI, by the System V ABI) and `platform/macos/msgSend.S` (MX-02; arm64, `self` in x0 and the selector in x1).

### 5.4 Closed class hierarchies **[Decided]**

**Problem.** For `s area` where `s: Shape`, the compiler can only make a direct call if it knows *every* class that could be behind `s` and which `area` each one uses. If any module compiled later, or any DLL, can subclass `Shape` and override `area`, that knowledge is never complete. Every send of an overridable message through a class-typed reference then has to be dynamic. Java's JIT works around this at runtime by speculating and deoptimising. We're ahead-of-time compiled and have no such safety net.

**Rule.** A concrete class can only be subclassed (`inherits`) by classes in the same module. Extension from outside a module goes through a `@[protocol]` class (§4.4). **[Changed 2026-12-27, D15, phase 28]** The one exception is a class marked `@[open]`: other modules may inherit it and override only its `@[open]` messages, and the compiler gives up the facts below for those alone. Inheritance is a code-reuse tool inside one module, and protocols are the extension point between modules.

`@[final]` on a class (no subclasses at all) or on a message (never overridden) was planned as an optimisation hint and a statement of intent inside the module. **[Dropped 2026-12-27, D12]** The compiler knows which messages are overridden, `@[override]` prevents overriding one by accident, and what isn't `@[open]` (phase 28) is closed to other modules anyway.

**Abstract messages [decided and built 2026-12-27, P27-03].** A message without a body leaves it to the subclasses, and makes its class one that can't be constructed. It's for bases with fields, where a protocol can't help. No word marks the class: the missing body says it, and the error names the message.

**What the compiler does with a closed hierarchy.** When compiling module `geometry`, it computes for each class and selector the set of implementations reachable from that static type:
- **One implementation** (the common case, for example an `area` that nobody overrides): a direct call, usable for inlining. Tier 1.
- **Several implementations**: the hierarchy is fixed, so the compiler can safely lay out a per-class **vtable** and dispatch with one indexed load. A small set can also become a type-check-and-branch on the class pointer. Vtables are normally *fragile* across modules: adding a method in a base class shifts every subclass's slots, which is C++'s fragile base class problem. Here no one outside the module can subclass, so the module always controls every slot.
- The hierarchy facts are written into the module's interface file. An importing module that sends `area` to a `Shape` reads "closed; implementations = {Shape>>area, Circle>>area}" and devirtualises the same way.

**What remains dynamic.** Sends through `@[protocol]`-typed values use itables (phase 8). Only reflection `perform:` and dynamically loaded code use `bob_msgSend`. A send through a *class* type is never dynamic.

**Costs.**
- You can't subclass another module's *concrete* class, for example a library base class with fields that users extend (UIKit `UIViewController` style). The workaround is a protocol plus composition or delegation, which Go and Rust force anyway. **[Phase 28]** `@[open]` opts a class out of this.
- Adding a subclass inside a module changes that module's interface (the implementation sets), so dependents must recompile. That's fine for source modules. Libraries have to bump their version (modules and versioning, §12 phase 7). **[Changed 2026-12-27, P28-03]** A bob DLL may add overrides without one: importers send to its classes through functions the DLL exports.
- `extends` blocks in other modules can still *add* new messages to a closed class. Added messages are statically dispatched and can't be overridden, so they don't break the analysis.

Prior art: Swift (`open`/`public`/`final`), Kotlin (final by default), C# (`sealed`) and Java 17 sealed classes all restrict subclassing. Go and Rust drop implementation inheritance entirely and extend through interfaces/traits. bob sits between them: inheritance inside a module, protocols across modules.

### 5.5 Blocks / closures
- Non-escaping literal blocks (the vast majority) are inlined or lowered to a local function plus a frame pointer, with zero allocation.
- Escaping blocks are ARC-managed closure objects (function pointer + captured context). Escape is inferred from the parameter type: `@[escaping]` on block parameters, Swift-style.
- **[Decided, built in phase 3]**
  - **Block types** are written in braces, like the blocks they describe, with the result after `->` as in a message declaration: `block { int32, int32 -> bool }`, `block { int32 }` (no result), `block { -> int32 }` (no parameters), `block { }` (neither). **[Decided 2026-11-27]**, replacing `[block takes: [T, …] returns: R]`; the old form is `sema.invalidBlockType` with the new spelling. The result was first written in brackets (`{ int32 [bool] }`), with `|` and `->` ruled out; **[Decided 2026-11-29]** it moves to `->` with message results (§3.6). A shape can be named, `type Transform := block { int32 -> int32 };`, and a named block type is always an alias because blocks match by shape. **[Decided 2026-12-24, 2026-12-28]** The word is required: a block type is `block { … }` and a tuple type `tuple [ … ]` (`bob-proposal-block-types.md`), so bare braces are always code and bare brackets in a type only group or list a generic's blanks.
  - **Bare `block` parameters are inferred from how the message body uses them**, and the message is compiled once. That's option A, chosen over per-call-site specialisation, which would be generics in disguise. The annotation is only needed when the body doesn't pin the type down.
  - **`return` never unwinds the stack.** In an inlined block it leaves the message, since the block is the message's own code. **[Decided 2026-11-30, the user's call]** In any other block it leaves that block, like a C++ lambda or a Swift closure. `return x;` gives the block's result, so it must match the block's result type, and an inferred block's result is the common type of its returns and its last expression. This replaces "`return` only in inlined blocks" (`sema.returnInBlock`), which made an early exit from a loop inside a block need a flag.
    - **The trap it brings** is Swift's `forEach` one: `tree each: { [n] if n = target { return n; } }` written to leave the message only leaves one call of the block. A block with no result rejects `return n;` with a message saying `return` leaves the block, not the message. A bare `return;` there acts like `continue`.
    - **Rejected:** Smalltalk non-local return (needs unwinding, and means nothing once the creating message has returned); a separate keyword or label for leaving a block (Kotlin's `return@forEach`), which adds syntax for what the plain word does.
  - **[Decided 2026-12-12, the user's call: D4, planned for phase 19, P19-01]** Every block is a function, inlined or not. This replaces the inlined exception above, which made `return` mean two things that the source didn't show (SR §1.1). **Built 2026-12-20 (P19-01c), details in `semantics.md` "Every block is a function":** an inlined block keeps its code in place; its `return` stores the value and goes to the block's end. Codes: `sema.missingBlockValue` and `sema.blockWithoutEffect` (E2), both with a `return …;` fix-it; `sema.jumpLeavesBlock` (`for` fix-it); `sema.returnInNilBlock` (option B, `if` fix-it); `sema.failInBlock`. Not decided before, built conservatively: a *failing send* inside an inlined block still reaches the message's `error` section or caller (only `fail` is an error), and a two-block `ifNil:ifNotNil:` whose value is used needs a `return` in both blocks.
    - **`return` in a block literal leaves that block** and goes back to whoever called it. That's true whether or not the compiler runs the block in place: inlining is an optimisation again and never changes meaning. A value goes further up only when each level returns it (`return Tasks run: { … return x; };`).
    - **Statement bodies aren't blocks.** The braces of `if`, `while`, `for`, `case` entries, the `error` section and `defer` belong to the statement. `return` there leaves the message, as now. A block follows a selector (`ifTrue: { … }`); a body follows a keyword (`if x { … }`).
    - **A block answers a value only through `return`.** The "last expression is the value" rule goes, with no exception for one-expression blocks: `{ [x] return x + n; }`. Messages already need `return`, and a block shouldn't get a hidden exception. A block without `return` answers its receiver (D16, §3.6).
    - **Consequences:** `break` and `continue` in a block can't reach a loop outside it (use `for`); `fail` in any block is `sema.failInBlock` (the `ifFailed { }` clause isn't a block, D8.2: it runs at the send and can't escape, so `fail` there leaves the message as in the `error` section; kept 2026-12-17, the user's call); `x := f ifFailed { [e] return 2; }` leaves the message with 2, as before D4, because the clause is a statement body (§3.5a E1, 2026-12-17); the value form is `x := f ifFailed { [e] 2 };`.
    - **`return` where it can do nothing is an error (decided 2026-12-17, the user's call: option B).** A `return` in a block given to `ifTrue:`, `ifFalse:`, `ifNil:` or `ifNotNil:` used as a statement can only end a block that was ending anyway; before D4 it left the message, so under D4 it silently does nothing (`(amount > balance) ifTrue: { return; };` then overdraws). It's an error with a fix-it to `if`, not a warning: it has no legitimate use, and a warning would let old code keep compiling with a changed meaning. `break`/`continue` in the blocks of `to:do:`, `timesRepeat:` and array `do:` are errors with a fix-it to `for`. Not affected: a bare `return;` in a block with no result (ends that run early, like `continue`), and a `return` whose value the runner reads (D19's `bool`). A `return x;` in a block whose type has no result was already `sema.unexpectedReturnValue`. Dropping `ifTrue:` and friends altogether (option C) was decided with D17 (§3.5, 2026-12-17), which removes this error for them; it stays for statement-level `ifNil:`/`ifNotNil:`, and the loop part stays.
    - **Failures (closed 2026-12-12, the user's call).** The `error` section works like a C++ `catch`: `return x;` there swallows the failure and ends the message normally; `fail e;` passes the same failure on (rethrow); `fail other;` passes on a different one. Doing nothing is still `sema.unhandledFailure`, so passing a failure on is always written (`error { [e] fail e; }`, shorter with D10). An `ifFailed { }` clause gives the value to use instead as a single expression (`ifFailed { [e] 0 }`), or, with statements, must leave: its `return` leaves the message, so one call's own exit (`io.bob` returns 50, 51, 52) is `ifFailed { [e] return 51; }` (§3.5a E1, 2026-12-17; this replaces "its `return` gives the value and carries on", and the `if more = nil { return 51; }` workaround). No guard statement for now; a `guard … else`-style form is left to D8/D10, decided on the code after the D4 migration.
- **[Decided 2026-12-24, after a trial from 2026-12-17, the user's call: D18] A block is an `ExecutableBlock`.** `{ … }` is shorthand for an instance of the class `ExecutableBlock`, a compile-time object first. The compiler promotes it only as far as it has to: inlined (no runtime object), a local function with a stack environment, a heap closure, or a plain C function pointer (§6.6). Representation is the compiler's choice; meaning is fixed by the class, which is what D4's "inlining never changes meaning" rests on.
  - **Three parts.** *Parameters* come from whoever runs it (`[i]`). The *context* comes from where it was written. The *result* goes back to whoever ran it. A block shape such as `block { int32 -> bool }` specialises the class the way `array of: int32` specialises `array`; bare `block` is the unspecialised one, inferred as now.
  - **Running it: `run` and `run:`.** `b run` for no parameters; `b run: 3` for one; `b run: [3, 4]` for several, a tuple shaped like the parameter list (D1). One argument needs no brackets because a one-entry `[ ]` is grouping. A one-parameter block receives its argument whole, even a tuple; an *n*-parameter block receives the *n* elements. No tuple is built at run time. `value`, `value:`, `value:value:` go (migration errors with fix-its): `value` reads as "what this holds", so it stays free for things that hold a result, such as an async task's `t value`.
  - **Labelled shorthand.** A block's parameter names are its labels, and a block type may carry them: `block { width: int32, height: int32 -> int32 }` (labels without brackets, the user's call 2026-12-20: `block { tuple [width: int32, height: int32] -> int32 }` already means one tuple parameter, and brackets keep meaning a tuple). Where the receiver's static type has labels, `area width: 3 height: 4` is shorthand for `area run: [width: 3, height: 4]`. Labels follow D1's tuple rules: labelled converts to unlabelled, not back, and a literal takes its labels from the expected type (its own parameter names are then local names, like D7's `label: (name: Type)`). Generic code uses `run:`. A block with no parameters has no shorthand. A parameter label that collides with a block message (`run`, or one added by an extension) is an error at the block type (built: `run`; blocks have no extensions yet).
  - **The context** is a named tuple of what the block took from where it was written: the environment bob already builds. The compiler infers it from the names the block uses, as before: by reference, boxed when a heap closure can change it, copied when read-only. It isn't part of the block's type, so any block of a shape is accepted whatever it captured, like a C++ `std::function`. Entries can be added explicitly when the block is created, for a snapshot instead of a reference or for state the block keeps between runs (C++ `[n = 0]() mutable`). The spelling is a compile-time message on the literal, `{ … } context: [count: 0]` (built in P19-08c; `context:` kept as the spelling, user's call 2026-12-20): each entry is a hidden local of the enclosing function, set where the block is made and seen only inside it, so the capture rules above give its meaning without new machinery. The context's shape is fixed once the block exists.
  - **`self` is the owner.** The object whose message wrote the block is a context entry, and like every captured name it keeps its name across the brace: `self` inside a block means what it means outside (C++ `[this]`). The block itself has no name; if a real need appears (recursion), it comes the C++23 way, as a declared parameter, not a keyword. The object running the block is not special: if the block needs it, it's passed as an argument.
  - **What a block can't do.** Its only outputs are its result and the variables in its context. It can't make whoever runs it stop, skip or leave; `return` leaves the block (D4), and `break`/`continue` never cross its edge. Stopping is the runner's decision, made from the block's result (`detect:`, `anySatisfy:`), and `for … in` manages that for you (D19 below).
  - **Compile-time queries** through `meta` (§8.3), zero cost: `b meta parameters`, `resultType`, `context` (each entry and how it's held), `escapes` and `escapeReason`, `representation` (inlined, function, stackFunction, heapClosure, cFunction). The same answers go through the semantic query API to Python (§11.4). `--explain-dispatch` prints them. Built in P19-08d. Two additions found while building it: `function` for a block that captures nothing (it has no environment, so neither "stack" nor "heap" is true); and the per-block queries (`context`, `escapes`, `escapeReason`, `representation`) need to know which block it is, so they work on a literal or a variable given one once, not on a parameter or field, which could hold any block of the type (`sema.invalidMeta`).
  - **Rejected:** a stored last result or an `isDone` flag on the block (shared between threads and recursive runs, needs resetting, costs every block a slot, and a runner that forgets to check ignores it silently); `self` meaning the block (every block that talks to its object would need another name for it, and `self` would be the one name that changes meaning at a brace: JavaScript's `var that = this`); a `caller` property (its type is unknown where the block is written, and when it is known it is the receiver already named next to the literal); call syntax `b(3, 4)` (a second way to invoke in a message language).
  - **Name (the user's call, 2026-12-17):** `ExecutableBlock`, not `Block`, leaving room for other kinds of block later (the §5.6 pattern: condition blocks, task bodies). Whether they share a `Block` base is decided when the second kind arrives.
  - **Settled 2026-12-20 (the user's calls, for the trial):** C function pointers (`cFunction { … }`, §6.6) run with `run`/`run:` too, so there is one way to run anything runnable (`value…` on them is the same migration error). `context:` stays the working spelling of explicit context entries. `ExecutableBlock` is the name in diagnostics and `meta` only; source keeps writing `block` and `block { T -> R }`.
  - **Open:** whether `extends ExecutableBlock { }` may add messages; whether a block type can carry a failure (`fail` in a block is `sema.failInBlock` today); `obj messageFor: "add:"` giving a block bound to `obj` (§5.6 item 2).
- **[Decided 2026-12-24, after a trial from 2026-12-17, the user's call: D19] `for … in` over your own classes, Go style.** A class with a `do:` whose block answers `bool` works with `for`: `true` means carry on, `false` means stop. The compiler turns the `for` body into that block: reaching the end or `continue` answers `true`, `break` answers `false`, and `return x` stores `x` in the enclosing message, answers `false`, and the message returns `x` once `do:` comes back. Nothing unwinds; every level returns normally. A `do:` that runs the block again after `false`, or after the loop has ended (because it kept the block), traps. This is Go 1.23's range-over-func; collection authors write the `do:` they already write (and trees stay plain recursion) instead of a separate iterator class. A pull-style `iterator`/`next` protocol, needed to walk two collections in step, can come later.
- **[Built in phase 8] Escaping closures.**
  - Escape is **inferred**, not annotated: the escape analysis that places objects (§4.3a) treats a block literal like an allocation. This replaces the Swift-style `@[escaping]` planned above.
  - A block that stays in its frame keeps a stack environment with no allocation. Any other block is an ARC heap closure.
  - Capture is always **by reference**, so a block behaves the same whether it escapes or not. A mutable variable captured by a heap closure lives in a shared heap box; read-only captures are copied. Each pass of a loop declares a new variable.
  - Block values are reference counted.
  - Details are in `docs/semantics.md`.

### 5.6 Blocks as a unifying concept **[Notes, to be designed]**
Captured ideas, not yet decisions. The guiding idea: **a block is anything in `{ ... }`**, and blocks are used for many purposes. scratch-lang already modelled some of these (`PreConditionBlock`, `PostConditionBlock` and `ThreadBlock` in `compiletime.h`).

**Pattern (2026-12-17, with D18):** a construct the compiler handles is described as a compile-time object with a class and a protocol, promoted to a runtime thing only as far as it must. `ExecutableBlock` (§5.5) is the first. Candidates: messages (`MessageMeta` grown with failure type, async, contracts, `unsafe`), contracts (condition blocks), task bodies (blocks that may run elsewhere), failure handlers, types, units. **Boundary:** these objects describe a construct and fix its meaning; they're queried through `meta` and Python, never used to rewrite code (that stays with `compiler` synthesis, §8.1). Statement bodies (`if`, `for`, `case`, `error`, `defer`) are deliberately not blocks and not objects (D4).

1. **Code blocks.** Message bodies, statement groups, control-statement bodies, and block arguments to messages such as `do:` (§3.5).
2. **Message objects (closures).** *(Non-escaping closures built in phase 3, see §5.5.)* A block is a first-class value: a lambda, closure or function pointer. It can be stored, passed and returned ("message blocks can be passed around"). Non-escaping blocks are free. Escaping ones are ARC closure objects (§5.5). To design:
   - the block type syntax (with no angle brackets, so probably inferred like containers);
   - whether a block can be taken from an existing message (`obj messageFor: "add:"` → block bound to `obj`);
   - whether a block with no captures is guaranteed to be a plain C function pointer, which matters for callbacks and interrupt vectors. **[Decided, §6.6]** yes, where a `cFunction` is expected.
3. **Pre- and post-condition blocks.** Optional per message, design-by-contract style. Sketch only:
   ```
   msg pop -> int32
       pre  { items isEmpty not }
       post { [result] items count = (old items count) - 1 }
   {
       return items removeLast;
   }
   ```
   To design:
   - the exact syntax;
   - `old` values in post-conditions;
   - when checks run (always, debug only, or per `@[contracts: ...]` level);
   - proving conditions at compile time and dropping the check, in line with "resolve at compile time";
   - whether protocol messages can declare contracts that implementers inherit.

   **Decisions (settled with the user from 2026-11-28; the sections' placement is item 4's decision 4):**
   1. **A failed plain contract is a trap.** A false `pre` condition is the caller's bug, and a false `post` the message's own, so they're fatal like the other runtime checks (item 4, decision 5). They never reach `error` sections. That keeps it safe to compile plain contracts out, since no code can depend on catching them.
      - The report names the part (precondition or postcondition), the message, the condition's text and its location: `bob: precondition failed in 'Robot move:': steps <= self remaining (robot.bob:12:9)`.
      - Ada (`Assertion_Error`), D (`in`/`out`), C++26 (terminate by default) and Swift's `precondition` do the same. Eiffel raises an exception that `rescue` can catch, which assumes unwinding.
   2. **Conditions are `check that: cond;`,** optionally `check that: cond because: "…"` (the user's idea). `check` is a built-in receiver.
      - It was first only allowed inside `pre` and `post` blocks.
      - **[Decided and built 2026-11-29, P12-13]** It's also the language's assertion, anywhere in ordinary code. There's no separate `assert:`: a bare `assert: x` isn't a valid send, and `self assert:` would collide with user messages.
      - A false body check traps (`bob: check failed in '…'`), and `ifFailed { }` doesn't catch it. It follows the same `@[contracts:]` / `--contracts=off` switches as plain contract checks.
      - The test programs in `tests/programs/run` use it instead of numbered `failures := failures + (self check: … id: N)` lines.
      - The block is otherwise ordinary code (locals, `if`, loops), so conditions can be checked per element: `for v in values { check that: v >= 0; }`.
      - The first false `check that:` stops the block.
      - A bare `bool` statement in the block is a compile error pointing to `check that:`, so a forgotten `check` can't silently do nothing.
      - `pre` and `post` must not change anything (no field assignments, no sends that change `self` or arguments), because checks may be compiled out. **[Built (P11-21, 2026-12-27) for everything but a message that changes its object inside; `semantics.md`, "Contracts".]**
      - Not chosen: every top-level statement being a condition (no loops), assigning conditions to a test object (reads as a mistyped assignment).
   3. **An `error { … }` block inside a `pre` or `post` turns it into a checked guard** (the user's idea). A false check then becomes an ordinary failure: the block fails with a value (`fail StackError empty`), making the message fail with that type (inferred), or answers a stand-in result.
      - Its `fail` leaves the message directly, not through the message's own `error` section, which is for the body's failures.
      - **A `pre`/`post` with an `error` block is always checked:** it's part of what the program does, so a setting that turns contracts off doesn't remove it.
      - **Its `[e]` is optional,** and the compiler makes it: `ContractFailure`, a record of `part` (`ContractPart pre`/`post`), `text` (the condition's source, or the `because:` text), `line` and `column`. Each check's values are compile-time constants, so nothing is allocated until a check fails. A plain contract's trap message is built from the same data.
   4. **Plain contracts are always checked unless turned off** (the user's call). There are two ways to turn them off, mirroring reflection's `@[reflect:]` and `--reflect-max`:
      - **`@[contracts: off]`** on a unit, class or message, for a check its author knows is too costly there. The innermost setting wins, like `@[overflow:]`, and it's visible to anyone reading the code.
      - **`bobc --contracts=off`** removes every plain contract in the unit being compiled, for measured release builds. No build flag turns contracts back on where the source says off.
      - **Guards** (a `pre`/`post` with an `error` block) are never removed by either.
      - **The setting is the unit's that the contract is written in.** A `pre` is checked inside its own message, so a library built with contracts on checks every caller, including programs built with them off.
   5. **No `old`: locals declared in `pre` are visible in `post`, and only there.** `pre` runs at entry, so what it computes is the entry value (`pre { before := items count; … }`, `post { [result] check that: items count = before - 1; }`).
      - The body can't see them (a compile error), so turning contracts off can't change what the body does.
      - Turning plain contracts off removes `pre` and `post` together. A guard `pre` is always checked, so its locals stay available to a plain `post`.
      - Not chosen: Eiffel's `old expr` or Ada's `X'Old`, which need new syntax (`old items count` already parses as a send). D and C++26 have no `old` at all.
   6. **Contracts on protocol messages and overrides.**
      - A protocol message whose body holds only `pre`/`post` sections is still a requirement, with a contract attached, not a default implementation.
      - **The protocol's contract applies to every implementation** and is checked inside each one, so direct calls are checked too.
      - **An implementation may add `post` checks** (promising more is always safe), checked along with the protocol's.
      - **It may not add `pre` checks** to a protocol message (demanding more breaks code written against the protocol). That's a compile error pointing to the protocol, or to checking in the body and failing.
      - **Overrides** follow the same rule with the base message's contract.
      - **Interfaces carry the contract.** As first written, `.bobi` files would hold the `pre`/`post` source for implementations in other modules to compile in. **[Revised and built 2026-11-29 (P11-09), the user's call:** the protocol's module compiles its pre and post into exported functions, and the `.bobi` says only which exist, how big pre's frame of locals is, and whether a guard can fail. The check text, the trap location and the contracts setting stay with the unit that wrote the contract (decision 4). Only protocols need this: classes are closed to their module, so an override is always in the same unit. See docs/semantics.md "Contracts".**]**
      - **A guard in a protocol's `pre`** must fail with the protocol message's declared `@[fails: T]` type.
      - Not chosen: Eiffel's `require else`/`ensure then` (loosening preconditions, with confusing combination rules). It can be added later without breaking code written under these rules.

   The `pre`/`post` design is complete; it's built with error handling (item 4). **[Built 2026-11-29 (P11-03): sections, `check that:`/`because:`, the trap report, guards with `ContractFailure`, pre locals in post, `@[contracts:]` and `--contracts=off`, no `pre` on overrides. Decision 6 within a unit built 2026-11-29: protocol contracts checked in every implementation (a contract-only protocol message stays a requirement), overrides run the base message's contract, protocol guards fail with the declared `@[fails:]` and make implementations fail. Across modules built 2026-11-29 (P11-09): exported pre/post functions, see decision 6. `ContractFailure` across modules built 2026-12-09 (P11-16): built-in types belong to no module, interfaces write them bare (this also fixed `IoError`, which was written qualified and unreadable). See docs/semantics.md "Contracts".]**
4. **Error-trapping blocks: a safer alternative to exceptions.** **[Stage 1 built 2026-11-28: `fail`, inferred failure, the `error` section, `ifFailed:` on any failing send, unhandled failures as errors. Stage 2 built 2026-11-29: `@[fails: T]` on protocol messages, overrides inferred (a family shares a calling convention), failures in interfaces (`@[fails:]`/`@[abiFails:]`). See docs/semantics.md "Error handling". Confirmed by the user 2026-11-29: a `fail` in the body of a message with an `error` section goes to the section, like a failing send (as `throw` inside `try`). `fail` is a reserved word written like `return` (`fail ParseError empty;`, no colon; the value is required). P11-04 built 2026-11-29: `File`'s operations fail with `IoError` through this machinery; the plain optional/`bool` forms were dropped (§10.3 decision 2). Failing `@[async]` messages built 2026-12-09 (the user's calls): the send answers `Task of: R fails: E`, the type written that way where it's written at all; `wait`, `wait:` and `wait:ifTimedOut:` fail with `E` and are handled like any failing send; every wait gets the error; dropping a failing task in a statement is `sema.droppedFailure`, but one kept and never waited on releases its error silently, as in C++, Swift and Delphi; the error must be shareable; traces restart at the wait. Nothing unwinds (§5.6 item 4 goal): a foreign exception passing through bob frames skips their releases, so C and C++ code must catch its own (documented in semantics.md).]** The goal is error handling without exception tables or stack unwinding, which are hard to make safe in kernels, drivers and across C boundaries. Direction to explore:
   - Errors are values that travel back through **ordinary returns**, the way Swift's `throws` is implemented or Rust's `Result` with `?`. ARC cleanup then happens at normal scope exits and nothing unwinds the stack.
   - An error block traps them:
     ```
     { f := File open: path; data := f readAll; }
         onError: { [e] log warn: e message; };
     ```
   - The compiler knows which messages can fail, so a send that can fail outside a handling block is a compile error unless it's explicitly propagated.
   - Open: how propagation is written; the error value type (a protocol? a union of error records?); and how hardware traps (overflow, bounds, divide-by-zero) relate. They're fatal by default, but a kernel may want to trap them in a block, for example to isolate a faulty driver.
   - **Decisions (being settled with the user one at a time, from 2026-11-28):**
     1. **The error value is chosen per message: a plain value or an object.**
        - A plain value is an integer, enum or record of plain data. It never allocates, which suits kernels and drivers (`IoError` is one).
        - An object is a class instance. It can carry a message, a cause and its own data, and families of errors can share a base class that handlers test with `isKindOf:`.
        - No per-module toggle: modules call each other, so a library must mean the same thing wherever it's built. The existing inferred checks keep object errors out of places that can't allocate: an interrupt handler or Platform hook can't call a message that fails with an object, as they already can't make a string.
        - **Error-return traces are a separate, switchable feature,** Zig-style. Each return that passes an error on records its source location in a small fixed buffer, so the error's path can be shown. No allocation, it works with plain errors, and the build turns it on or off (on for debug, off for a kernel release). Fuller dumps can build on it. **[Built 2026-11-29 (P11-05). The user's calls: on by default for debug builds (`-O0`), off above, and always controllable with `--error-traces=on|off`. A handler can both print the trace (`Console writeTrace`, allocation-free) and read it as values (`Console trace`, an array of `TraceStep`). Steps are where a failure starts (`fail`, a failing `File` send), where a handler passes it on, and where a send's failure is caught. See docs/semantics.md "Error-return traces".]**
        - Not chosen: enums only (no details travel with the error), objects only (every failure allocates), a per-module switch between them.
     2. **Whether a message can fail, and with what, is inferred from its body.** A message fails if it uses `fail`, or passes on a failure from a send it makes. Its error type is the type of what it fails with. The user's reason: keeping declarations in sync with what code throws never works well (Java's checked exceptions are the cautionary tale), and bob already infers escape, sharing and interrupt safety.
        - **Any message may declare it (P20-02, built 2026-12-21):** optional, checked against the body and the overrides, and useful on a module's public messages. Inference stays the default.
        - **Protocol messages declare it,** `@[fails: SinkError] msg take: …`, because their implementations can live in modules that don't exist yet. Implementations fail with that type or not at all. Overrides within a class hierarchy are inferred, since classes are closed to their module and the compiler sees them all; an `@[open]` message (phase 28) declares it, as a protocol's does.
        - **Interfaces write the inferred failure out,** like escape summaries. A change that makes a message start failing changes the interface's fingerprint, so dependents are told to recompile instead of breaking silently.
        - **One error type per message.** A body that would fail with two different types is a compile error that asks for one to be converted.
        - **Entry points can't fail:** `main`, interrupt handlers, C exports and Platform hooks have no bob caller to pass it to. Neither, for now, can a block that outlives its send. Inlined blocks (`ifTrue:`, `do:` …) pass failures on to their message.
        - Not chosen: an attribute on every failing message, or the error type in the result brackets (both need keeping in sync by hand).
     3. **Handling: one optional error block per message** (the user's idea; Eiffel's `rescue` clause is the precedent; written as the body's `error { [e] … }` section, decision 4).
        - A failure from any send in the body that isn't handled at the send goes there. The block **handles** it (its value becomes the message's result) or **passes it on** with `fail e` or `fail` with a converted error. So passing on is explicit, written once per message, and there's no `try`.
        - **`ifFailed { [e] … }` on a single send** still works and comes first, for when one failure has an obvious fallback or needs converting. `File … ifFailed { }` is this form.
          - **Spelling: `ifFailed { [e] … }`, no colon (decided 2026-12-12, D8.2, the user's call; provisional, to revisit once it has been used in practice; built 2026-12-12, P19-06: `parse.oldFailureHandler` with a fix-it, applied to the repository by `bobc --fix`).** The handler is a clause the parser attaches to the send in front of it, the same word as `defer ifFailed { }`, so it can never merge into a selector: `v := t wait: 10 seconds ifTimedOut: { return 0; } ifFailed { [e] return 9; };` is the message `wait:ifTimedOut:` plus a handler. The rule: a word with a colon is part of a message; a bare word directly before `{` is part of the language (`defer ifFailed {`, `unsafe {`). It binds where `ifFailed:` did, to the whole send before it; parentheses narrow it. The old `ifFailed:` is a migration error with a fix-it; the analyzer's suffix splitting and `sema.ifFailedSelector` go, and a selector ending in `ifFailed:` is ordinary again. Not chosen: hardening `ifFailed:` (fixes the compiler's ambiguity, not the reader's), `catch:` (suggests unwinding), `else:` (vague). **Revisit if** the colon/no-colon difference proves too easy to miss when reading or writing code.
        - **[Reversed 2026-12-17, the user's call; built 2026-12-21, P20-01b] The `error` section receives every type the body can fail with.** Its `e` is "one of these types", and `case e { IoError: …  CountError: … }` narrows it in each arm, with completeness checked. The union stays inside the section: what the message itself fails with (what it passes on with `fail`) is still one type, so callers and interfaces never see a union. The user's reason: requiring a conversion at every send whose type differs made the common case more complicated than the union does. Converting at the send with `ifFailed { [e] fail … }` stays allowed but is no longer needed for that; once this is built, whether `fail` in `ifFailed { }` should stay is to be reconsidered, leaving `ifFailed` for recovering with a value. **Settled 2026-12-21** (phase 20 plan): it stays, because the section sees neither the body's locals nor which send failed. Unrelated object errors are told apart without class `case`, since the section knows which type arrived; telling subclasses of a joined class apart needs it (P25-02).
          - *Replaced:* **No unions for errors** (the user's earlier decision). Everything that reached the block had one type, so `e` was an ordinary value, and a body with sends failing with different types was a compile error at the second one, pointing to `ifFailed { }` to convert it there.
          - Object errors may share a base class or protocol, as mixed array literals do (`TimeoutError` and `RefusedError` reach the block as `NetworkError`). That's ordinary class typing, not a union.
        - **Execution doesn't resume** after the failing send. The block stands in for the rest of the body, and reference counting has already cleaned up through normal exits.
        - The block sees the parameters, `self` and fields, not the body's locals, which a failure may have left unassigned.
        - **A send that can fail with nothing to handle it is a compile error** (the user's rule; errors, not warnings, because ignored failures are the bug class this prevents). Nothing to handle it means no `ifFailed:` on it and no `onError:` in its message.
        - Entry points (`main`, interrupt handlers, C exports, Platform hooks) may have an `onError:`, but it must handle, not fail on.
        - Not chosen: `try`/`?` at each send that passes a failure on, several typed `onError:` blocks. (A switch over an error union was also not chosen at first; reversed 2026-12-17, above.)
     4. **Where they're written: inside the message body, as sections** (the user's design). `pre { … }`, `post { … }` and `error { [e] … }` are sections of the body, at its top level, each at most once:
        ```
        msg load: path:string -> Config
        {
            pre { path isEmpty not }

            text := File readText: path ifFailed { [e] fail (ConfigError cantRead: path) };
            return self parse: text;

            post { [result] result entries isEmpty not }
            error { [e] return Config defaults; }
        }
        ```
        - **The order in the source doesn't matter**; the compiler always treats them as pre, post, error. The convention is the one above: `pre` first, the code, then `post` and `error` at the end.
        - `pre`, `post` and `error` are contextual: special only directly before `{` at the start of a statement at the body's top level, so they stay usable as names elsewhere (`error := …`, `x error`).
        - The `error` section's rules are decision 3's `onError:` block, renamed. That covers what it handles, `fail` to pass on, no unions, no resuming, and seeing parameters, `self` and fields but not the body's locals.
        - `pre`/`post` (§5.6 item 3) get their own questions later: `old` values, when the checks run, and protocol contracts.
        - Not chosen: `onError:` after the body's closing brace, or the sections between the signature and the body.
     5. **Hardware and runtime traps stay fatal, outside error handling.** Traps are overflow, division by zero, an index out of range, an invalid pointer and the other runtime checks.
        - **Errors are expected failures** (a missing file, bad input), which programs handle. **Traps are bugs**, where continuing means running with broken assumptions. `error` sections don't see traps.
        - Making them catchable would make nearly every message fail (almost all do arithmetic or indexing), and decision 3's rule would then flag nearly every send. It would also need stack unwinding, which bob avoids.
        - **Where a check is expected to fail,** use a send that reports it instead of trapping. `at:ifAbsent:` and `wait:` already do; more of the same shape can be added as needed (for example arithmetic that answers nil on overflow).
        - **Kernels decide what a trap does** through the freestanding `halt:` Platform hook (print, halt, reboot), as Zig's custom panic handler does.
        - **Future direction: task-level isolation.** A trap in a started task would end only that task, and whoever waits on it would see it failed, as with Rust's thread panics and Erlang's processes. It needs its own design: bob's tasks share memory and nothing unwinds, so a dead task's objects aren't released the way an Erlang process's are.
        - **What others do:**
          - Catchable, built on unwinding: Java/C# exceptions, Ada `Constraint_Error`, Delphi/Free Pascal `ERangeError`/`EIntOverflow` with `{$R+}`/`{$Q+}`, Go `recover`, Windows SEH for C/C++.
          - Fatal, and kept apart from errors: Swift traps (with `&+`, `addingReportingOverflow`), Rust panics (thread-isolated; `panic = abort` in kernels; `checked_add`), Zig (with a replaceable panic handler).
          - Isolated, not recovered: Erlang's "let it crash" with supervisors.
          - Kernels: Linux oops kills the task; microkernels restart driver processes.
          
          Bob belongs with Swift, Rust and Zig.
   6. **Scoped cleanup: `defer` (D3).** **[Decided 2026-12-11]** **Built 2026-12-11** in phase 18 (P18-04).
      ```
      file := self open: path;                 # fails with LoadError
      defer { file close; }                    # every exit, in reverse order
      base := self pages: count;
      defer ifFailed { self free: base; }      # only if the scope is left by a failure
      …
      return base;                             # success: the pages are handed over
      ```
      - **`defer { … }`** runs when its enclosing scope exits by any route: falling off the end, `return`, `fail`, a failing send going to the section or out of the message, `break`, `continue`. Braces are mandatory, as for every control body. `defer` becomes a reserved word.
      - **`defer ifFailed { … }`** runs only when the scope is left by a failure: a `fail`, or a failing send nothing handles at the send, whether the failure goes to the `error` section or out of the message. An `ifFailed:` handler that ends in `return` is an ordinary return, so it doesn't count. An optional `[e]` sees the error, as in an `ifFailed:` block. `ifFailed` is a contextual word here (like `of` after a `case` subject), so no second reserved word is needed.
      - **Scope, not message** (Swift, Zig; not Go). In a loop body it runs every iteration, and nothing piles up at run time.
      - **Order:** defers run in reverse, and only those that were reached. They see locals as they are at exit, not copies taken at the `defer`. They run before ARC releases the scope's locals. The `error` section can't see body locals, so the body's defers run before the section.
      - **The body can't leave:** no `return`, `fail`, or `break`/`continue` out of it. A failing send inside needs `ifFailed { }`, as inside a section. In a contract a `defer` is `sema.contractChanges`. Elsewhere its body is checked like other code (`@[noalloc]` included).
      - **Its place next to `destroy`:** a resource with a type of its own gets an owning class whose `destroy` frees it (`File`, and owned COM pointers and handles in phase 21). ARC then cleans up on every path, failure included, with nothing written at the use site. `defer` is for what has no owner: raw pages, borrowed handles, C memory in freestanding code, and actions that aren't resources (restoring state, re-enabling interrupts, counters). It's cleanup without declaring a class.
      - **Rejected:**
        - `{ … } ensure: { … }` / `ifCurtailed:` nest one level per resource (`use:` stays for the cases where a block reads best).
        - Letting the `error` section see body locals that are definitely assigned covers only failures and is fiddly to analyze.
        - A success-only form (D's `scope(success)`) is rarely used; code before `return` does the job.
        - Go's message-level `defer` piles up in loops.
        - A separate keyword (`errdefer`, `undo`) costs a second reserved word.
5. **Thread blocks.** Blocks as the unit of concurrency, possibly combined with error blocks. Sketch:
   ```
   t := { self crunch: chunk } fork;            # runs on another thread
   r := t join;                                 # result, or the error it trapped
   { ... } forkAll: workers onError: { [e] ... };
   ```
   To explore:
   - structured concurrency (threads started in a block must finish before the block exits);
   - rules for what a thread block may capture (immutable values, or atomically refcounted objects only);
   - how ARC atomicity (§6.1) interacts;
   - kernel-mode equivalents (work items, deferred procedure calls).

---

## 6. Memory management

### 6.1 Model **[Proposed]**
- Swift-style ARC for class instances and the storage of built-in types. The compiler inserts `retain`/`release`. Parameters are passed +0 (borrowed) by default, which removes most traffic. Returns are +1.
- Locals live in stack slots. Scope exit releases. "Stack-based reference counting": objects proven not to escape (escape analysis) are allocated *on the stack* with no refcount traffic at all.
- `weak` (zeroing, yields an optional) and `unowned` reference modifiers break cycles. No cycle collector. **[Built in phase 8]** as the attributes `@[weak]`/`@[unowned]` on fields and variable declarations (`@[weak] me := self;` breaks a closure cycle). Weak and unowned references count in the header's flags. A destroyed object's memory stays until they're gone, so no side table is needed. Reading an unowned reference to a destroyed object traps.
- Value semantics with copy-on-write for `string`, `array`, `dictionary`, `set`. Assignment copies the reference and bumps the count, and mutation copies only if the count is > 1.
- Refcounts are atomic by default (correct across threads). Later optimisation: non-atomic for objects proven thread-local.
- **[Built 2026-12-30, P33-03 and P33-11]** The counts stop at a limit and don't wrap. A reference count that reaches 2^31 stays there, and the object is never freed. The count of weak and unowned references stops at 2^23, and the object's memory then stays. `semantics.md`, "Reference counting (ARC)" and "Weak and unowned references".
- **[Built in phase 4]** The first implementation uses a deliberately simple, safe scheme:
  - owned variables and fields;
  - borrowed parameters;
  - owned call results;
  - per-statement temporaries;
  - class-typed locals released at function exit;
  - field loads retained while in use.

  Retain/release are runtime calls (`bobRetain`/`bobRelease`), not yet inlined. Details are in `docs/semantics.md`. Optimising the retain/release traffic (+0 field reads proven safe, inlined atomics) is later work, ideally on a mid-level IR (§11.1).
- **[Built after phase 5]** Escape analysis and stack placement of objects (§4.3a). Locals that only ever hold stack objects get no retain/release calls at all. Elsewhere (`self` inside the object's own messages, parameters) a stack object still sees the calls, but its immortal flag makes them return at once.

### 6.2 Tracked allocator
Every block the allocator hands out carries a header:
```
struct BlockHeader {        // 16 bytes, 16-byte aligned payload follows
    TypeInfo* type;         // class object or built-in type info
    uint32    refCount;
    uint32    flags;        // heap/stack, immutable, has-weak-refs, ...
};
```
Size comes from the allocator's size class (small blocks) or a large-block record. This enables:
- `sizeOf`/type queries on any live block (reflection, debugger, leak reports; scratch-lang already reports leftover bytes at exit),
- validation in debug builds (header magic, double-free detection),
- typed deallocation (the destructor is found from `type`).

Allocator: start on `HeapAlloc` (as scratch-lang does), then replace it with a size-class allocator over `VirtualAlloc`. The platform layer exposes `pageAlloc`/`pageFree` so the freestanding profile can plug in a kernel page allocator. **Built 2026-11-28:** `platform/common/pageHeap.cpp`, size classes from 32 bytes to 4 KB in 64 KB chunks, plus page runs for larger blocks. Its page source is `platformAllocatePages`/`FreePages`/`ReallocatePages`: the process heap on Windows (resized in place with `HeapReAlloc`) and the `Platform` hooks when freestanding. Debug validation and typed headers (the `BlockHeader` above) are not done yet: the block header is `{size, sizeClass, magic}`. **Rewritten 2026-11-29:** blocks up to 256 KB have no block header. Their size class (52 classes: 16-byte steps to 128, then four per power of two) comes from a slot map with one byte per 64 KB slot, and medium blocks get classes instead of page runs. Every block is still zeroed before use (the user's call: it's a safety measure). **Per-thread heaps 2026-11-29 (the user's call):** each thread allocates from its own heap with no lock, and blocks freed on another thread return to their owner through a lock-free remote list. **Memory goes back 2026-11-29 (P11-13):** an empty chunk joins a shared pool, and past an adaptive limit (4 MB, growing as decommitted chunks are needed again) its pages are decommitted. The Windows page source is now `VirtualAlloc`. See docs/benchmarks.md "The object heap".

### 6.3 Safety rules
- Bounds checks on all indexed access. The optimiser elides them when it can prove the index is in range.
- No pointer arithmetic, raw pointers or reinterpretation outside `unsafe` blocks/messages.
- No use-after-free in safe code (ARC + no raw pointers).
- Uninitialised reads are impossible (definite-initialisation analysis, or zero init).

### 6.4 Systems / OS profile
- `unsafe` gives typed pointers (`p: pointer to: uint32;`, same annotation style as `array of:`; see §6.5), `address`, reinterpret, volatile access through `volatilePointer to: T`, I/O ports and processor instructions (`port of: T`, `Cpu`; no free-form inline asm, see §6.7), `@[packed]`/`@[align:]` records, `@[extern: "C"]` and interrupt handlers (`@[interrupt]`, §6.8).
- **Freestanding profile** (`bobc --profile=freestanding`): no OS layer. The program supplies the page allocator and output hooks. The runtime core (ARC, containers, strings, msgSend) still works.

#### Freestanding hooks **[Decided 2026-11-28, built in phase 9f]**
```
extends Platform {
    unsafe msg allocatePages: count:uint64 -> [pointer to: uint8]? { … }      # nil → "out of memory" trap
    msg freePages: pages:[pointer to: uint8] count:uint64 { … }
    msg write: bytes:[slice of: uint8] stream:int32 { … }                    # traps' messages, leak reports
    msg halt: reason:int32 { … }                                              # after a trap
}
@[extern: "C"] msg efi_main: image:uintptr table:[pointer to: SystemTable] -> uintptr { … }
```
**Decisions**
1. **The program supplies the hooks with `extends Platform { … }`.** There's no new syntax. `Platform` is a built-in that exists only under `--profile=freestanding|uefi` (hosted: `sema.platformHosted`). Its four messages have fixed signatures, checked the way protocol requirements are (`sema.invalidPlatform` shows the expected declaration, `sema.unknownPlatformHook` lists the hooks). Each one is optional:
   - no `allocatePages:`: every allocation traps "out of memory".
   - no `write:`: output is thrown away.
   - no `halt:` (or one that returns): `cli; hlt` forever.
2. **Hooks must not allocate or touch reference counting.** They run inside the allocator and inside traps, so they get 9e's inferred check through everything they call statically (`sema.platformUnsafe`, with the call chain).
3. **The program supplies pages, not a `malloc`.** The runtime has its own allocator over them (`platform/freestanding/freestandingMemory.cpp`): size classes from 32 bytes to 4 KB carved from 16-page chunks, and page runs for anything bigger. It assumes one processor; interrupt handlers can't allocate (§6.8), so nothing re-enters it. **[Changed since]** That file is gone: freestanding programs use the allocator every platform shares, `platform/common/pageHeap.cpp` (§6.2), over the same hooks, which `platform/freestanding/freestandingPlatform.cpp` calls.
4. **No `main`.** A freestanding image starts at the C export that `--entry=<symbol>` names. The analyzer checks that it exists (`sema.noEntry`), and a `main` is `sema.invalidMain`. `--profile=uefi` is freestanding with `efi_main` as the entry, linked with `/subsystem:efi_application` into a `.efi`. UEFI uses the Windows x64 calling convention, so 9c's exports fit it as they are.
5. **Rejected:**
   - Well-known C symbols (Embedded Swift's `posix_memalign`/`putchar`): unchecked signatures, runtime names in user code, and no allocation rule.
   - Registering hooks at run time: anything that allocates before registration fails, and the order can't be checked.

**As built.** The compiler always emits the four C entry points the runtime calls (`bobPlatformAllocatePages`, `bobPlatformFreePages`, `bobPlatformWrite`, `bobPlatformHalt`, `abi.h`), each around the program's hook or a default. `write:` gets its slice built from `(bytes, count)`. The link uses `bobrtFreestanding.lib` and no `kernel32`. The image has no imports and keeps its base relocations. `tests/programs/uefi/uefiHello.bob` boots under QEMU/OVMF: it reserves its heap pages from the firmware, allocates strings and a 2001-element array, writes to COM1 through `port of: uint8`, then ends with an index trap whose message goes out through `write:` and whose `halt:` leaves QEMU through `isa-debug-exit`.

| | How hooks are supplied | Signature checked | No-allocation rule | Missing hook |
|---|---|---|---|---|
| Rust `no_std` | `#[panic_handler]` fn, `#[global_allocator]` static implementing `GlobalAlloc` | yes | no | compile error (panic), link error (alloc) |
| Zig freestanding | `pub fn panic` in the root file overrides the default; allocators are passed explicitly | yes | no | default used |
| Embedded Swift | well-known C symbols the user defines | no | no | link error |
| **bob** | `extends Platform { … }` | yes | yes (§6.8's check) | defaults |

Sources: [Rust panic handler](https://doc.rust-lang.org/nomicon/panic-handler.html), [GlobalAlloc](https://doc.rust-lang.org/std/alloc/trait.GlobalAlloc.html), [Rust UEFI targets](https://doc.rust-lang.org/rustc/platform-support/unknown-uefi.html), [Zig panic handler](https://ziglang.org/documentation/master/#Panic-Handler), [Embedded Swift user manual](https://github.com/swiftlang/swift/blob/main/docs/EmbeddedSwift/UserManual.md), [/SUBSYSTEM](https://learn.microsoft.com/en-us/cpp/build/reference/subsystem-specify-subsystem).

### 6.5 Pointers **[Decided 2026-11-27, built in phase 9a]**
The guiding requirement was **reliability first, then understandability**. The design came out of a survey of how other systems languages handle raw pointers (the comparison and sources are below).

```
unsafe msg acknowledgeInterrupt {
    apic: volatilePointer to: ApicRegs := 0xFEE00000 asPointer;  # traps if null or misaligned
    apic.eoi := 0;                       # exactly one 32-bit volatile store
}

unsafe msg firstEntry: table:[pointer to: Table]? -> uint32 {
    table ifNil: { return 0; };
    return table.entries contents;       # non-null inside, checked once
}

msg sum: frame:Frame -> uint32 {
    raw: pointer to: uint8 := unsafe (frame address asPointer);
    bytes := unsafe (raw slice: frame meta size);
    total: uint32 := 0;
    for b in bytes { total := total + b; }   # bounds-checked, outside unsafe
    return total;
}
```

**Decisions**
1. **Non-null by default.** `pointer to: T` is never null. A nullable pointer is the optional `[pointer to: T]?` (same size, nil is address 0), unwrapped with `ifNotNil:` like any optional. Firmware and C interfaces are full of nullable pointers, so the checks happen once, at the boundary.
2. **One item vs. a buffer.** `pointer to: T` points at one `T`. It has no indexing, and its only arithmetic is the explicit `p advancedBy: n` (in elements). A buffer is a `slice of: T`: a pointer and a count, made once in unsafe code (`p slice: n`). Its `at:`/`at:put:`/`for` are bounds-checked and work in safe code.
3. **Volatile is part of the pointer type: `volatilePointer to: T`.** Every access through it is exactly one volatile load or store of the accessed field's width: never merged, split, repeated or elided. Field access through it (`apic.eoi`) touches only that field. There's no `@[volatile]` on ordinary variables, and volatile is never a synchronisation tool (atomics are separate).
4. **A pointer to a local can't outlive its frame.** The escape analysis that places objects on the stack rejects a pointer made by `x address` (or derived from one) that is returned, stored in a field, container or through a pointer, captured by a block, or passed to a parameter its message keeps (`sema.pointerEscapes`).
   - Class instances and their fields have no `address`, since ARC could free them.
   - Fields of `@[packed]` records have no `address`, since the pointer would be unaligned.
5. **Checked conversions.** `n asPointer` (integer to pointer) and `p asPointer` (reinterpret) take the target type from context, or from `asPointer: T`. They trap (`invalid pointer`) on address 0 or on misalignment for the target type. Converting to an optional pointer gives nil for 0. `p asUIntPtr` gives the address.
6. **Small, visible unsafe regions.** `unsafe` marks a message, a `{ }` group or a parenthesised expression, never a whole module (before phase 19, `@[unsafe]`, which could also mark a single statement). Pointer values can be held and passed in ordinary code. Making one (`address`, `asPointer`, `slice:`) and using one (`contents`, `contents :=`, `p.x`, `advancedBy:`) needs `unsafe`. Blocks written inside a region are inside it (built in phase 9), C-function-pointer blocks included.
   - **`unsafe` becomes a contextual keyword (D5).** **[Decided 2026-12-12, the user's call; built 2026-12-12, P19-02: `parse.unsafeAttribute` with fix-its, applied by `bobc --fix` (which now also applies parse-level fix-its); the statement-level form went with the attribute]** `unsafe { … }`, `unsafe (expr)` and `unsafe msg …` (after any attribute group: `@[noalloc] unsafe msg …`) replace `@[unsafe]`. It's a boundary that changes what code may do, not metadata, so it reads as a keyword, as in Rust, C# and Swift 6.2. It's a keyword only before `{`, `(` or `msg`, none of which is valid after a name today, so a variable, selector or program called `unsafe` still works. `@[unsafe]` becomes a migration error with a fix-it (like `sema.setterSyntax`), and the repository's uses are converted from the diagnostics. The redundant `@[unsafe] ( … )` wrappers inside the window procedures of `examples/win32/hello.bob` and `examples/direct2d/text.bob` go (SR §2 read them as evidence that blocks don't inherit the region; they always did).
7. **Names that read well.** Load and store are `p contents` / `p contents := v` (a setter, phase 15), because `value` already means "run this block". Field access goes through the pointer, so it's `p.x`, not `(p contents).x`.
8. **Records hold optional pointers.** Records start zero-filled, so a pointer field in a record (or a fixed-array element) must be `[pointer to: T]?`, as with `Class`. Class fields and locals can hold non-null pointers.

Left out for now: pointers that may legitimately hold address 0 (Zig's `allowzero`), const pointers, and pointers into strings or arrays (they belong with the C interface, 9c).

**What other languages do**

| | Null | One item vs. buffer | Volatile | Arithmetic |
|---|---|---|---|---|
| C | always nullable | same type | type qualifier | `p + n` anywhere |
| Zig | non-null; nullable is `?*T` | `*T`, `[*]T`, bounds-checked `[]T` | in the pointer type (`*volatile u8`) | many-item pointers only |
| Rust | raw pointers nullable; `NonNull<T>` and references not | slices | per access (`read_volatile`) | explicit `add`/`offset` |
| Swift | non-null; nullable is `UnsafePointer<T>?` (changed on purpose) | buffer pointers | none | `advanced(by:)` |
| Go | nullable | one `unsafe.Pointer` | none | `unsafe.Add`, strict rules |
| Ada / Oberon | nullable | address type separate from pointers | object aspect / `SYSTEM.GET`/`PUT` | on addresses only |

**Findings behind the decisions**
- **Null.** Null references are the "billion-dollar mistake" (Hoare). Swift deliberately made its pointer types non-nullable, with an optional for the nullable case, so C's `_Nullable` annotations carry over. Its integer-to-pointer conversion is failable for the same reason. Zig's `*T` is non-null too, with `?*T` for nullable.
- **Bounds.** Out-of-bounds access is the main memory-bug class. Zig keeps single-item pointers (no indexing) separate from many-item pointers and from bounds-checked slices. Clang's `-fbounds-safety` and Checked C retrofit the same idea onto C.
- **Volatile.** The Linux kernel accesses MMIO through accessor functions. Its "volatile considered harmful" note is about volatile on ordinary shared data, and it keeps volatile for device memory such as DMA rings. The Rust embedded community found that ordinary references to MMIO are unsound, because the compiler may add reads, and an extra read can clear an interrupt status or pop a FIFO byte. Field projection must not go through an intermediate reference (`&raw`). Zig puts volatile on the pointer type so it can't be forgotten on one access.
- **Provenance and integer casts.** Pointers carry provenance: Rust's strict-provenance APIs, C++ P3744, CHERI capabilities. On CHERI, a pointer round-tripped through a plain integer can't be dereferenced. So integer-to-pointer conversion stays explicit and rare, and goes through `uintptr`.
- **Unsafe regions.** Google reports that Android's Rust code has about 1000× fewer memory-safety vulnerabilities per line than its C/C++. Small, auditable `unsafe` regions are part of why. Go's `unsafe.Pointer` rules show how subtle pointer/integer round trips get when they're allowed freely.
- **Taking addresses.** Rust's `addr_of!` exists so that taking an address doesn't create an intermediate reference. Swift scopes addresses of variables to a closure (`withUnsafeMutablePointer`). bob instead uses its escape analysis to keep a local's pointer inside its frame.

**Sources**
- Zig: [language reference (pointers)](https://ziglang.org/documentation/0.12.1/), [pointer types comparison](https://slicker.me/zig/pointers.html), [C pointers](https://zig.guide/working-with-c/c-pointers), [docs mirror](https://www.mintlify.com/ziglang/zig/language/pointers), [optional C pointers](https://ziggit.dev/t/invalid-use-of-optional-c-pointer/4965)
- Rust: [`std::ptr` (provenance, `addr_of!`, volatile)](https://doc.rust-lang.org/std/ptr/index.html), [`NonNull`](https://doc.rust-lang.org/nightly/std/boxed/../ptr/struct.NonNull.html), [Comprehensive Rust: volatile MMIO](https://google.github.io/comprehensive-rust/bare-metal/aps/mmio.html), [Patina: MMIO](https://opendevicepartnership.github.io/patina/dev/hardware_access/mmio.html), [why references are unsound for volatile MMIO](https://vineelkovvuri.github.io/blog/2026-04-11-rust-references-and-volatile-mmio), [safe-mmio](https://docs.rs/crate/safe-mmio/0.3.0), [UCG issue on VolatileCell](https://github.com/rust-lang/unsafe-code-guidelines/issues/411)
- Linux: [volatile considered harmful](https://docs.kernel.org/6.16/process/volatile-considered-harmful.html)
- Swift: [making pointer nullability explicit](https://forums.swift.org/t/making-pointer-nullability-explicit-using-optional/1859), [why `UnsafePointer(bitPattern:)` is failable](https://forums.swift.org/t/why-is-unsafepointer-bitpattern-failable/11038), [UnsafePointer source](https://fuchsia.googlesource.com/third_party/swift/+/141f61f3c887a81aa5d7a66e843f5e5e9a31ca02/stdlib/public/core/UnsafePointer.swift)
- Go: [`unsafe` package](https://golang.google.cn/pkg/unsafe/), [`unsafe.Add` proposal](https://docs.google.com/document/d/1yyCMzE4YPfsXvnZNjhszaYNqavxHhvbY-OWPqdzZK30/pub)
- Ada and Oberon: [`Address_To_Access_Conversions`](https://ada-rapporteur-group.github.io/ARM/Ada_2022/RM-13-7-2.html), [GNAT address clauses](https://gcc.gnu.org/onlinedocs/gnat_rm/Address-Clauses.html), [Oberon SYSTEM module](https://www.mathematik.uni-ulm.de/oberon/0.5/lib/man/SYSTEM), [SYSTEM.GET/PUT pitfalls](https://blackboxframework.org/archive/2000/0580.html)
- Provenance and CHERI: [adapting C to CHERI](https://www.cl.cam.ac.uk/~pffm2/sosp2023_cheri_tutorial/exercises/6_adapt-c/answers.html), [Explicit Provenance APIs (P3744R0)](https://isocpp.org/files/papers/P3744R0.html), [porting CRuby to CHERI](https://arxiv.org/pdf/2603.05645)
- Bounds safety: [Clang `-fbounds-safety`](https://rocm.docs.amd.com/projects/llvm-project/en/docs-7.2.2/LLVM/clang/html/BoundsSafety.html)
- Null: [Hoare, "Null References: The Billion Dollar Mistake"](https://www.infoq.com/presentations/Null-References-The-Billion-Dollar-Mistake-Tony-Hoare/)
- Unsafe regions in practice: [Google, "Rust in Android: move fast and fix things"](https://blog.google/security/rust-in-android-move-fast-fix-things/?hl=fr)

### 6.6 C functions and C function pointers **[Decided 2026-11-27, built in phase 9c]**
```
type CompareFn := cFunction { [pointer to: int32], [pointer to: int32] -> int32 };

class Kernel {
    @[extern: "C"] msg GetStdHandle: which:uint32 -> uintptr;               # import: no body
    @[extern: "C", symbol: "qsort"] msg sort: base:[pointer to: int32] count:uintptr size:uintptr by:CompareFn;
}

unsafe {
    h := Kernel GetStdHandle: 4294967284u32;
    Kernel sort: buf count: n size: 4 by: { [a, b] a contents - b contents };   # captures nothing: a plain C function
}

@[extern: "C"] msg efi_main: image:uintptr table:[pointer to: SystemTable] -> uintptr { … }   # export: has a body
```

**Decisions**
1. **Imports are message declarations without a body**, like a protocol's required messages, so there's no new syntax. `@[extern: "C"]` makes the message class-side (a C function has no `self`). The C symbol is the first keyword; later keywords are bob labels only, and arguments are passed in order. `@[symbol: "…"]` names the symbol instead. Linking stays as §11.2 decided (import libraries, `.def` files), nothing in the source.
2. **Exports are the same declaration with a body**: the message is also defined under its C name with the C ABI (UEFI's `efi_main` in 9f). bob code calls it like any message.
3. **Every call to an imported C function needs `unsafe`**, because the compiler can't check the declaration against the real function, and a mismatch is silent memory corruption. Safe APIs are bob wrappers.
4. **Only C types cross** (`sema.notCType`): integers, reals, `bool` (C `_Bool`), `char`, enums, records of plain data (C layout), pointers, C functions, and optional pointers and C functions (nil is 0). Not classes, strings, containers, blocks, slices or other optionals; a slice is passed as `s pointer` and `s count`.
5. **`cFunction { T… -> R }` is a C function pointer**: the block-type shape behind a word, so it can't be mistaken for an ARC closure. It's never null; `[cFunction { … }]?` is the nullable one. A record field or fixed-array element must be the optional one. A named cFunction type is an alias, like a named block type. It's called with `run`/`run:` inside `unsafe`, like a block (D18; `value:` before phase 19).
6. **A block literal that captures nothing becomes a cFunction** where one is expected (Swift's `@convention(c)`). Using a local, a parameter or `self` from around it is `sema.cFunctionCaptures`; it may use constants and send class-side messages. Code is never freed, so a callback C keeps can't dangle. Per-call state goes through the C API's context pointer. This answers §5.6's question about capture-free blocks.
7. **Nothing unwinds across the boundary**: bob has no exceptions and traps end the process, so Rust's `C-unwind` problem (RFC 2945) doesn't arise.
8. **Pointers passed to C are assumed not kept**: passing `x address` to a C parameter is allowed (the escape analysis treats C parameters as not keeping it). Keeping it would be the C side's obligation, which the `unsafe` call accepts.

**As built (Windows x64 C ABI).** A record of 1, 2, 4 or 8 bytes crosses as an integer of that size; any other record by reference to a copy, and a returned one through a hidden pointer. `bool` crosses zero-extended. An import compiles to a small internal wrapper around the C call, so bob call sites stay static calls; an export gets a C-named thunk around the bob function. A module's interface keeps its imports (`@[extern: "C", symbol: …]`); exports appear as ordinary messages. Not yet: `void*` (opaque pointers), strings and arrays passed to C, variadic functions, conventions other than the platform's C one (interrupt entry is `@[interrupt]`, §6.8), and linking DLLs beyond the runtime's `kernel32.def` (`--import-def`; built in phase 12 as `.def` inputs and `@[links:]`, §11.2).

**[Ports]** Each system has its own C rules, chosen by the target in `codegen/codegenExtern.cpp`. Linux follows the System V x86-64 ABI (LX-12, 2026-12-31, `cPassingSystemV`): a small record crosses in registers by the class of each half, and 8- and 16-bit integers are extended. The few kinds of record that GCC and clang pass differently are refused, and so are records with bit-fields (LX-13) (`Analyzer::checkCTypes`). macOS follows Apple's arm64 rules (MX-07 and MX-08, 2026-12-30, `cPassingArm64`). `semantics.md`, "ABI (Windows x64, and the differences on the other systems)".

**What other languages do**

| | Import declaration | Function-pointer type | Nullable | Capturing closures | Call safety |
|---|---|---|---|---|---|
| Zig | `extern fn` | `*const fn(..) callconv(.c) R` | `?*const fn` | n/a | ordinary |
| Rust | `unsafe extern "C" { }` block | `extern "C" fn(..) -> R` | `Option<extern "C" fn>`, same ABI | rejected | unsafe unless declared `safe` |
| Swift | imported from headers | `@convention(c)` | `Optional` | rejected ("cannot be formed from a closure that captures context") | ordinary |
| C# | `extern` + DllImport | `delegate* unmanaged[Cdecl]` | null | `[UnmanagedCallersOnly]` static methods only | unsafe |
| Ada | `pragma Import (C, …)` | access-to-subprogram + `Convention (C)` | null | n/a | ordinary |
| Odin / Delphi | `foreign` block / `external` | `proc "c"` / procedural type + `cdecl` | nil | method pointers can't be passed | unchecked |

**Findings behind the decisions**
- Every language surveyed puts the C convention in the function-pointer type, and a mismatch is a compile error (C# CS8786, Ada's convention rule).
- Non-null by default with an optional for null (Zig, Rust) matches §6.5.
- Swift, C# and Delphi all refuse capturing closures as C callbacks and fall back on the C API's `void*` context parameter.
- None of them checks imports against the real C headers; Odin's own guides warn that a wrong declaration is accepted silently. Hence calls are unsafe.

**Sources**
- Zig: [nullable C callbacks](https://ziggit.dev/t/how-to-check-if-non-null-pointer-is-not-null/13834), [unwrapping optional function pointers](https://ziggit.dev/t/c-function-pointers-cast-error/3280), [Zig interop guide](https://jkingston.github.io/zig_guide/ch12_interoperability.html), [ABI compatibility](https://tamnd.github.io/brain/write/book/zig/17/8.md)
- Rust: [`Option<extern "C" fn>` PR](https://github.com/rust-lang/rust/pull/34258/files), [function-pointer layout (UCG)](https://rust-lang.github.io/unsafe-code-guidelines/layout/function-pointers.html), [function references discussion](https://internals.rust-lang.org/t/maybe-rust-should-have-function-references-too/21612/55), [external blocks](https://doc.rust-lang.org/reference/items/external-blocks.html), [RFC 3484 unsafe extern](https://rust-lang.github.io/rfcs/3484-unsafe-extern-blocks.html), [2024 edition guide](https://doc.rust-lang.org/edition-guide/rust-2024/unsafe-extern.html), [RFC 2945 C-unwind](https://rust-lang.github.io/rfcs/2945-c-unwind-abi.html), [panic=abort fix #96959](https://github.com/rust-lang/rust/pull/96959)
- Swift: [capturing closures as C function pointers](https://forums.swift.org/t/a-c-function-pointer-cannot-be-formed-from-a-local-function-that-captures-context/67311), [wrapping C callbacks](https://forums.swift.org/t/wrapping-c-callbacks-in-swift-closures/29047), [SILGen tests](https://sources.debian.org/src/swiftlang/6.0.3-2/swift/test/SILGen/c_function_pointers.swift), [context-pointer workaround](https://developer.apple.com/forums/thread/112276), [`@closureContext` pitch](https://forums.swift.org/t/add-api-that-makes-it-easier-to-interoperate-with-c-callbacks/62718)
- C#: [function pointers proposal](https://learn.microsoft.com/dotnet/csharp/language-reference/proposals/csharp-9.0/function-pointers), [UnmanagedCallersOnly](https://learn.microsoft.com/dotnet/api/system.runtime.interopservices.unmanagedcallersonlyattribute), [calling conventions](https://learn.microsoft.com/dotnet/standard/native-interop/calling-conventions), [CS8786 example](https://gist.github.com/tannergooding/9d763b4320c3ceeabee3a2d1a722ba01)
- Ada: [ARM B.1](https://docs.adacore.com/live/wave/arm05/html/arm05/RM-B-1.html), [GNAT calling conventions](https://gcc.gnu.org/onlinedocs/gnat_ugn/Calling-Conventions.html), [comp.lang.ada callback thread](https://groups.google.com/g/comp.lang.ada/c/8J5VAcy5uBQ)
- Odin and Delphi: [Odin binding to C](https://odin-lang.org/news/binding-to-c/), [Odin wiki](https://github.kxpsado.workers.dev/odin-lang/Odin/wiki/Binding-to-C/597dd16f18e80e3121c934676f07890454af6cb4), [Odin foreign lessons](https://odin-lessons.pages.dev/15-foreign-and-bindings.html), [Delphi procedures and functions](https://docwiki.embarcadero.com/RADStudio/Athens/en/Procedures_and_Functions), [Delphi callbacks](https://www.oreilly.com/library/view/borland-delphitm-6/0672321157/0672321157_ch06lev1sec11.html)

### 6.7 I/O ports, processor instructions and assembly **[Decided 2026-11-27, built in phase 9d]**
```
record Uart { data: port of: uint8; lineStatus: port of: uint8; }

unsafe msg put: c:uint8 on:Uart {
    while ((on.lineStatus contents) and 0x20) = 0 { Cpu pause; }   # one `in al, dx` per test
    on.data contents := c;                                         # one `out dx, al`
}

unsafe msg enterKernel {
    Cpu disableInterrupts;
    Cpu loadIdt: idt address asUIntPtr limit: 4095;
    efer := Cpu readMsr: 0xC0000080;
    Cpu writeMsr: 0xC0000080 value: efer or 1;
}

features := Cpu cpuid: 1;        # user mode too: no unsafe needed
```
Code that needs real assembly (context switch, trampolines, SMP start-up) goes in a `.asm` file, assembled by MASM and passed to bobc: `bobc kernel.bob switch.obj`. Its functions are imported with `@[extern: "C"]` (§6.6).

**Decisions**
1. **No free-form inline asm.** Three narrow tools instead: typed ports, `Cpu` messages for single privileged instructions, and separate assembly files for everything else. This is what MSVC does on x64 (it has no inline asm, only intrinsics and MASM), and how Go and the Windows kernel are built.
2. **`port of: T` mirrors `volatilePointer to: T`.** The width (`uint8`, `uint16`, `uint32`) is part of the type, so no single access can get it wrong. `contents`/`contents :=` are exactly one `in`/`out`, and `advancedBy:` steps through a register bank. Making a port (`asPort`) and using one need `unsafe`; holding and passing one don't. A port is a plain `uint16`: port 0 exists, so it isn't a non-null type and records hold it directly.
3. **`Cpu` messages are written once, in the compiler.** Each is fixed LLVM inline asm with exactly named registers and a memory clobber, tested once. Users never write a constraint string. Privileged instructions need `unsafe`. `pause`, `timestamp` (`rdtsc`) and `cpuid:` don't, because they also work in user mode. `loadGdt:limit:` takes a base and a limit, so no one has to build the packed 10-byte pseudo-descriptor by hand.
4. **Every port and `Cpu` access is a compiler barrier** (`sideeffect` + `~{memory}`). Linux's `inb`/`outb` leave the memory clobber out. bob keeps it so that DMA buffers and MMIO writes before an `out` are never reordered past it, which matters more for reliability than the few cycles it costs.
5. **Assembly files go through the linker, not the language.** bobc takes `.obj`/`.lib` inputs. A module packs its `.obj` files into its own library, so a module with assembly helpers is used like any other.
6. **A general `asm` expression may come later**, if a real need shows up that these don't cover. It would follow Rust's `asm!` (named `in`/`out` operands, options such as `nomem`/`nostack`), not GCC's constraint strings. Interrupt entry, the usual reason for inline asm in a kernel, is `@[interrupt]` (§6.8).

Left out for now: `cpuid` on other leaves' records (one `CpuidResult` for all), `xgetbv`, `wbinvd`, `swapgs`, `lgdt` from a pointer, string port I/O (`rep insw`), and other architectures. **[macOS port, 2026-12-30]** For a target whose processor is arm64, a port's `contents`, `@[interrupt]` (§6.8) and every `Cpu` message but `pause` are compile errors, `sema.notOnTarget`.

**What other languages do**

| | Inline asm | Port I/O |
|---|---|---|
| C (GCC/Clang) | extended asm, constraint strings | hand-written `inb`/`outb` asm |
| MSVC x64 | none | `__inbyte`/`__outbyte` intrinsics |
| Rust | `asm!` with named operands and options | `Port<T>` (x86_64 crate) on `asm!` |
| Zig | GCC-style `asm volatile` (output syntax marked unstable) | none built in |
| D | DMD: its own Intel-syntax assembler; LDC/GDC: GCC style | none built in |
| Odin | asm templates that behave like intrinsics | none built in |
| Go | none; separate `.s` files only | none built in |
| Free Pascal | `asm … end` blocks | `ReadPort`/`WritePort*`; `PORT[]` kept for compatibility only |

**Findings behind the decisions**
- GCC-style constraint strings are a small language of their own. Missing `"memory"` clobbers are a recurring kernel bug: the i8k driver miscompiled until it was made `asm volatile`, and GCC decided that `volatile` doesn't imply a memory clobber. The kernel's objtool patches prefer memory clobbers over `volatile`.
- Even good libraries get hand-written constraints wrong: an early `x86_64` crate wrote `outl` with `{al}` instead of `{eax}`. Constraints written once in the compiler and tested remove this class of bug.
- Rust's RFC 2873 replaced the raw LLVM/GCC-style form because it was "error-prone" with "no safeguards".
- MSVC dropped inline asm on x64 and points to intrinsics or MASM files. Go never had inline asm. Free Pascal keeps `PORT[]` arrays only for compatibility and recommends its port functions.

**Sources**
- Rust: [inline assembly reference](https://doc.rust-lang.org/reference/inline-assembly.html), [RFC 2873](https://rust-lang.github.io/rfcs/2873-inline-asm.html), [new asm syntax post](https://blog.rust-lang.org/inside-rust/2020/06/08/new-inline-asm/), [pre-RFC discussion](https://internals.rust-lang.org/t/pre-rfc-inline-assembly/6443), [x86_64 port.rs 0.14.2](https://docs.rs/x86_64/0.14.2/src/x86_64/instructions/port.rs.html), [x86_64 0.2.1 (`{al}` for `outl`)](https://docs.rs/x86_64/0.2.1/src/x86_64/instructions/port.rs.html), [x86::io](https://docs.rs/x86/latest/x86/io/index.html)
- GCC and Linux: [Extended Asm](https://gcc.gnu.org/onlinedocs/gcc/Extended-Asm.html), [rules to avoid common extended asm mistakes](https://nullprogram.com/blog/2024/12/20/), [i8k thread](https://lore.kernel.org/all/AANLkTim48YSGCdtPLqpPyELA8w-Jo=zMGkDN3omJW1ec@mail.gmail.com/), [i8k analysis](https://lore.kernel.org/all/20101115185848.GI2583@sunsite.ms.mff.cuni.cz/), [objtool: memory clobber vs volatile](https://lore.kernel.org/all/YeQei0xNzMq7bFdg@zn.tnic/T/)
- MSVC: [inline assembler (x86 only)](https://learn.microsoft.com/en-us/cpp/assembler/inline/inline-assembler?view=msvc-160), [`__inbyte`](https://learn.microsoft.com/en-us/cpp/intrinsics/inbyte?view=msvc-140), [MASM for x64](https://learn.microsoft.com/en-us/cpp/assembler/masm/masm-for-x64-ml64-exe?view=msvc-140)
- Zig: [Assembly Syntax Explained (langref mirror)](https://git.jakstys.lt/motiejus/zig/file/doc/langref/Assembly%20Syntax%20Explained.zig/)
- D: [inline assembler spec](https://dlang.org/spec/iasm.html), [GDC inline assembly](https://gcc.gnu.org/onlinedocs/gcc-16.2.0/gdc/Inline-Assembly.html)
- Odin: [inline asm docs](https://odin-lang.org/docs/inline-asm/), [design essay](https://gingerbill.org/article/2026/08/20/designing-odins-inline-asm)
- Go: [Go assembler guide](https://go.dev/doc/asm)
- Free Pascal: [I/O port access (go32)](https://www.freepascal.org/daily/doc/rtl/go32/ioports.html), [`ports` unit](https://www.freepascal.org/~michael/docs-demo/ivory/ports/), [Lazarus hardware access](https://wiki.lazarus.freepascal.org/Hardware_Access)

### 6.8 Interrupt handlers **[Decided 2026-11-28, built in phase 9e]**
```
class Kernel {
    @[interrupt] msg timer: frame:[pointer to: InterruptFrame] { … }                         # IRQ: no error code
    @[interrupt: 14] msg pageFault: frame:[pointer to: InterruptFrame] errorCode:uint64 { … } # #PF pushes one
}

entry := Kernel interruptEntry: "pageFault";    # the uint64 address that goes into the IDT
```

**Decisions**
1. **A compiler-generated entry stub, not LLVM's interrupt calling convention.** The handler compiles as an ordinary bob function. For each one the compiler emits a small stub, written once and tested. The stub:
   - saves the registers the Windows x64 ABI lets a called function change: `rax`, `rcx`, `rdx`, `r8`–`r11` and `xmm0`–`xmm5`. The handler preserves the rest itself, as any function does under the ABI.
   - runs `cld`, because interrupted code may have left the direction flag set.
   - aligns the stack to 16 bytes, reserves the 32-byte shadow space and calls the handler.
   - restores the registers, drops the error code if there is one, and returns with `iretq`.

   This is the Linux structure (assembly entry stubs calling C handlers), but bob users never write the stub. It's the same idea as 9d's `Cpu` messages.
2. **Reals are allowed in handlers.** bob emits only SSE (no x87, MMX or AVX), so `xmm0`–`xmm5` are all the floating-point state a call can disturb, and the stub saves them. Windows x64 has no red zone, so kernels built for the System V ABI's red-zone problem doesn't arise.
3. **Spelled `@[interrupt]` and `@[interrupt: n]`**, replacing the earlier plan of `@[callconv: interrupt]`. There's no other convention to choose between: `@[extern: "C"]` already covers C. Interrupt messages are class-side, can't be called from bob code, and can't be in protocols.
4. **The CPU's frame arrives as `frame:[pointer to: InterruptFrame]`.** `InterruptFrame` is a built-in record of `rip`, `cs`, `rflags`, `rsp` and `ss` (all `uint64`), like `CpuidResult`. A pointer lets a fault handler change `rip` inside `unsafe`.
5. **The error code is checked against the vector at compile time.** GCC's manual warns that "the system will crash if the wrong kind of handler is used". With `@[interrupt: n]` for n from 0 to 31, the compiler knows whether the CPU pushes an error code (vectors 8, 10–14, 17, 21, 29 and 30 do) and requires or rejects the `errorCode:uint64` parameter to match. A plain `@[interrupt]` (IRQs from 32 up, software interrupts) can't take one.
6. **The IDT address comes from `X interruptEntry: "name"`.** The string literal must name an `@[interrupt]` message of `X`; anything else is a compile error. The result is the stub's address as a `uint64`.
7. **Handlers mustn't allocate or touch reference counting, and the compiler infers this rather than asking for an annotation.** The handler and everything it calls statically must not:
   - allocate.
   - retain or release: no class instances, strings, containers or closures.
   - send dynamically or use reflection.

   The allocator and reference counting aren't reentrant, so an interrupt arriving in the middle of either would corrupt the heap or deadlock. The error names the call chain, for example "pageFault → log: makes a string (line 40)". Imported C functions are allowed, because the `unsafe` call already says the programmer vouches for them.

**As built.** The stub is a naked LLVM function holding one fixed inline asm block, which calls the handler through an `i` operand. It also saves `rbp`, because it uses `rbp` to find the CPU's frame after aligning the stack. The check runs over the semantic model after the unit has no other errors, and it's conservative: any value of a reference-counted type counts, even a stack-placed object, and calls into other modules' bob code are rejected because their bodies can't be seen. The end-to-end test enters the stubs from user mode with a fake frame (`iretq` to the same privilege level is allowed) and checks that the handler sees the frame and error code and that every volatile register survives. See semantics.md, "Interrupt handlers".

Left out for now: `swapgs` and interrupts from user mode, IST stacks, saving the full register state for context switches (that stays in `.asm` files, §6.7), and turning interrupts back on inside a handler (they stay off for the whole handler).

8. **Handlers that own their data [decided 2026-11-28, P9-22].** A handler and normal code need data both can see. Without a check, normal code can be interrupted halfway through changing it.
   - **Research** (see the sources below): C kernels and embedded Rust use globals guarded by turning interrupts off (`spin_lock_irqsave`, `critical_section::Mutex`). Ada attaches a handler to a protected object, which blocks the interrupt whenever any of its operations runs. Windows hands each device's ISR its device extension. RTIC has the compiler work out the masking for each resource. The user chose the safe-language form, **handlers belong to the object that owns their data**: safety is the point, and it's what C/C++ are criticised for.
   - **Which handlers are the object's: the normal rule** (the user's choice). An `@[interrupt]` message belongs to the object, like any message; `@[interrupt, static]` is class-side, as every handler was before. Not chosen: inferring it from whether the body uses `self`.
   - **Binding:** `kb interruptEntry: "irq"` stores the object for that handler's stub and answers the stub's address for the IDT. The object is pinned (never released), because the hardware can call it at any time. The stub passes it as `self`.
     - One object per handler message (my call). Binding a different object to the same handler traps; the same object again is fine.
     - Two devices of one class need two stubs. That's left for later, as Windows does with its interrupt objects.
   - **What a handler can touch in `self`:** only `@[atomic]` and `@[spinLock]` fields, checked like the rest of the handler rules (`sema.interruptUnsafe`). Messages it sends to `self` are called directly and checked the same way.
   - **`@[spinLock]` fields** hold plain data only: numbers, enums, records, fixed arrays and optionals of them, nothing reference counted. The handler touches them, so they can't allocate.
     - `f use: { [v] … }` in normal code saves the flags, turns interrupts off, takes the spin word, runs, and restores everything on every exit. In a handler, interrupts are already off, so it only takes the spin word.
     - Only under `--profile=freestanding|uefi` (my call), because `cli` is privileged.
     - Not `unsafe` (my call): the compiler enforces the rules, so nothing is left to vouch for.
     - It counts as protected for the inferred shareable rule (stage 6), ready for more processors.
   - **Deferred work, the DPC/`k_work` way:** `@[deferred] msg keysReady { … }` is an instance message with no parameters and no result.
     - Sending it, from a handler or anywhere, queues the object's preallocated work item. A second send before it runs does nothing, as with Windows DPCs and Zephyr work items. Details travel through `@[atomic]`/`@[spinLock]` fields, never through arguments, which would need slots that can fill up or be overwritten. This replaces §10.4 decision 6's argument-copying direction.
     - `Interrupts runDeferred`, called from the program's main or idle loop, runs everything queued, in order, with interrupts on, and answers how many ran (my call: a freestanding program has no scheduler to run it automatically). Only under the freestanding profiles.
   - **Built** (P9-22). Tested under QEMU in ring 0 with a real `iretq`: a bound handler fills a `@[spinLock]` record and queues deferred work; three interrupts run it once.
     - The interrupt check reports a plain field or a wait before the reference-counted local it comes with, because that says what to change.
     - A bound object is pinned (immortal and not counted as a leak), so retaining it in the handler is a no-op.
   - **First real use: the bootloader sketch** (`docs/boot.md`, 2026-11-28). A bob UEFI loader loads, relocates and starts a bob kernel, which takes local-APIC timer interrupts through a bound `Timer`.
     - It needed one addition, `Cpu codeSegment` (`mov %cs`): an IDT gate names the code segment the kernel runs in, and the firmware's selector isn't known in advance.
     - Relocation arithmetic used `@[overflow: wrap]`, as intended for modular arithmetic.

   Sources: [Embedded Rust Book](https://docs.rust-embedded.org/book/concurrency), [Ada RM C.3.1](https://ada-rapporteur-group.github.io/ARM/Ada_202Y/AA-C-3-1.html), [RTIC resources](https://rtic.rs/1/book/en/by-example/resources.html), [Linux locking guide](https://www.kernel.org/doc/html/v5.3/kernel-hacking/locking.html), [KeInsertQueueDpc](https://learn.microsoft.com/windows-hardware/drivers/ddi/wdm/nf-wdm-keinsertqueuedpc), [Zephyr workqueues](https://docs.zephyrproject.org/latest/kernel/services/threads/workqueue.html).

**What other languages do**

| | How handlers are written | Error code | Registers saved | Allocation and blocking in handlers |
|---|---|---|---|---|
| GCC/Clang | `__attribute__((interrupt))` | chosen by the signature; the wrong one crashes | all used ones; SSE/x87 not saved, so `-mgeneral-regs-only` is needed | unchecked |
| Rust | `extern "x86-interrupt"` (unstable since 2017) | chosen by the signature | all; MMX/x87 not saved | unchecked |
| Zig | `callconv(.x86_64_interrupt)` | chosen by the signature | LLVM's | unchecked |
| MSVC | none (assembly) | — | — | — |
| Linux | assembly `idtentry` stubs + C handlers | the stub handles it | the stub saves them | rule: no sleeping, `GFP_ATOMIC` only |
| Ada | `Attach_Handler` protected procedure | — | the runtime saves them | potentially blocking calls are a bounded error |
| **bob** | compiler-generated stub + ordinary bob function | **checked against the vector** | Windows x64 volatile set, `cld` | **checked at compile time, through calls** |

**Findings behind the decisions**
- **LLVM's `x86_intrcc` has a poor record.**
  - It mis-aligned the stack when the CPU pushes an error code, so saving XMM registers with `movaps` faulted. That was fixed in r299383 (2017), and the fix was disputed again in bug 45215 (2020).
  - It doesn't save MMX or x87 state.
  - Passing the frame by reference broke in LLVM 12.
  - The first parameter has needed `byval` since 2020.
- **Rust built `extern "x86-interrupt"` on it**, and that has stayed unstable since 2017 (#40180). The feature's own author said the LLVM implementation was unsuitable for 64-bit kernels at the time.
- **GCC's attribute has its own pitfalls.** It doesn't save MPX, SSE, MMX or x87 state, so handlers need `-mgeneral-regs-only`. Bug 69575 found that the direction flag may be wrong on entry.
- **Linux doesn't use a compiler attribute.** Its `idtentry` macros emit assembly entry stubs that call C handlers, so the kernel controls `swapgs`, stack switching and entry/exit order.
- **Interrupt context forbids blocking and allocation that can block.** Linux bans sleeping locks (even `mutex_trylock`) and `GFP_KERNEL` in IRQ handlers. Ada makes potentially blocking operations in protected actions a bounded error, and `Detect_Blocking` turns them into `Program_Error`.
- **The Windows x64 ABI makes the stub small and fully specified.** `rax`, `rcx`, `rdx`, `r8`–`r11` and `xmm0`–`xmm5` are volatile, everything else is preserved by the called function, and the direction flag is expected to be clear.

**Sources**
- GCC: [x86 function attributes](https://gcc.gnu.org/onlinedocs/gcc/x86-Attributes.html), [GCC 13 x86 function attributes](https://gcc.gnu.org/onlinedocs/gcc-13.3.0/gcc/x86-Function-Attributes.html), [2016 commit adding the interrupt attribute](https://gcc.gnu.org/pipermail/gcc-cvs/2016-June/215510.html), [bug 69575: direction flag in handlers](https://gcc.gnu.org/pipermail/gcc-bugs/2016-June/547463.html), [bug 68661: no_caller_saved_registers trashes stack](https://gcc.gnu.org/pipermail/gcc-bugs/2016-June/547465.html), [bug 66960: add interrupt attribute](https://gcc.gnu.org/pipermail/gcc-bugs/2016-February/535198.html), [RFC: x86 interrupt and exception handlers](https://gcc.gnu.org/pipermail/gcc/2015-September/219054.html)
- Rust: [tracking issue #40180](https://github.com/rust-lang/rust/issues/40180), [unstable book: abi_x86_interrupt](https://doc.rust-lang.org/unstable-book/language-features/abi-x86-interrupt.html), [PR #39832](https://github.com/rust-lang/rust/pull/39832), [Phil Opp: CPU exceptions](https://os.phil-opp.com/cpu-exceptions), [x86_64 crate IDT](https://docs.rs/x86_64/0.14.9/src/x86_64/structures/idt.rs.html)
- LLVM: [r299383: re-align the stack when an error code is pushed](https://lists.llvm.org/pipermail/llvm-commits/Week-of-Mon-20170403/442414.html), [bug 45215: breaks stack alignment with an error code](https://lists.llvm.org/pipermail/llvm-bugs/2020-March/082188.html), [byval required on x86_intrcc parameter 0](https://lists.llvm.org/pipermail/llvm-commits/Week-of-Mon-20201214/862575.html), [x86-64-intrcc.ll tests](https://sources.debian.org/src/llvm-toolchain-19/1%3A19.1.7-3/llvm/test/CodeGen/X86/x86-64-intrcc.ll), [issue 41189](https://github.com/llvm/llvm-project/issues/41189)
- Zig: [PR #3977: interrupt calling conventions](https://gh.hhj520.top/ziglang/zig/pull/3977/{{ revealButtonHref }}), [a Zig microkernel using `.x86_64_interrupt`](https://tangled.org/pci.express/frostium/commit/329ce7f4cf2949e21fab34302ad97c58f2e35024)
- Linux: [idtentry.h](https://sources.debian.org/src/linux/6.1.4-1/arch/x86/include/asm/idtentry.h), [x86 kernel entries](https://kernel.org/doc/html/v6.6/arch/x86/entry_64.html), [sleeping things (kernel locking)](https://kernel.org/doc/htmldocs/kernel-locking/sleeping-things.html), [mutex in an IRQ handler review](https://lore.kernel.org/all/YeSRUVmrdmlUXHDn@lunn.ch)
- Ada: [ARM C.3.1 (Attach_Handler)](https://docs.adacore.com/live/wave/arm05/html/arm05/arm22-C-3-1.html), [ARM 9.5.1 (potentially blocking operations)](https://ada-rapporteur-group.github.io/ARM/Ada_202Y/AA-9-5-1.html)
- Windows x64 ABI: [x64 calling convention](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention), [x64 software conventions](https://learn.microsoft.com/cpp/build/x64-software-conventions), [Old New Thing: x64 register table](https://devblogs.microsoft.com/oldnewthing/20220831-00/?p=107077)

---

### 6.9 Importing C headers, GUI programs and DLLs **[Proposed 2026-11-29, phase 12]**
**Goal.** Use the Win32 API, and later other C libraries, from bob without writing declarations by hand, and build GUI programs and DLLs.

**Where bob stands.** §6.6 is the base, and it's enough for hand-written imports: C imports and exports, `cFunction` callbacks from capture-free blocks, C-layout records, and the Windows x64 ABI. Missing for real Win32 work:
- **opaque handles** (`HWND`, `HDC`, `void*`);
- **strings passed to C** (`LPCWSTR`, which is UTF-16, and `LPCSTR`);
- **unions** (`LARGE_INTEGER`, `INPUT`, the `WPARAM`/`LPARAM` payloads);
- **bit-fields**;
- **variadic functions** (`wsprintfW`);
- **import libraries** beyond `kernel32` (§11.2's `--import-def` was never built);
- **a GUI subsystem** (`/subsystem:windows`).

**The tool: `bobimport`**, the idea behind newui's `reflectgen` (libclang over the real headers) aimed at bob. **[Built 2026-11-29 (P12-01), stage 1: the generator, with `LPCWSTR` as `[pointer to: WCHAR]?` until strings into C exist. `examples/win32/hello.bob` opens a window, runs a message loop and paints GDI text through it. See docs/bobimport.md. Macro constants are written untyped and adapt to each use as literals do (P12-10, the user's call 2026-11-29). Handles are opaque types used as `HWND?` (P12-02).]**
- **It uses libclang from bob's own LLVM build.** LLVM 23.1.2 ships `libclang.dll` and `clang-c/Index.h`, so there's no new toolchain. Clang 23 also parses current MSVC and Windows SDK headers without reflectgen's STL-version workaround.
- **It's written in C++ over the libclang C API**, as a `tools/bobimport` executable (as built: the library `src/import` and a thin main in `src/tools/bobimport`). It's tested in `bobTests` like everything else, and built so the Python layer (§11.4) can drive it later.
- **It reads a small manifest**: the headers, the defines (`WIN32_LEAN_AND_MEAN`, `UNICODE`, `_WIN32_WINNT`), and name filters for what to take (`CreateWindowExW`, `WM_*`, `WS_*`, …). It follows the type dependencies of what's selected, so a binding is the closure of what you asked for, not all of `windows.h`.
- **It writes ordinary bob.** The output is a `module win32` whose `interface { }` holds records, enums, named types and `@[extern: "C", symbol: …]` messages. That's reviewable source, compiled into a `.bobi` and `.lib` like any module. Programs then `import win32;`.
- **It writes a `.def` for each DLL** the selected functions come from. `bobc` turns it into an import library with `llvm-dlltool`, as it already does for `kernel32` (§11.2). The module's interface records which libraries it needs (`@[links: "user32"]`), so a program that imports it links them without being told. **[Built 2026-11-29 (P12-05): bobimport writes `@[links: …]` on the module; `bobc win32.bob` makes the libraries from the `.def` files beside it.]**
- **Macro constants** (`WS_OVERLAPPEDWINDOW`, `WM_PAINT`, `CW_USEDEFAULT`) are the hard part of Windows headers. The tool evaluates each selected object-like macro through clang itself, by compiling `constexpr auto value = (MACRO);` and reading the result. Values are exact, with no hand-written expression parser, and macros that aren't constants are skipped with a note.
- **Quality, not a transliteration:**
  - Each `HANDLE`-like type stays distinct (`HWND` isn't an `HDC`), so mixing them up is a compile error.
  - Nullable pointers become optional pointers, from SAL annotations (`_In_opt_`) where present.
  - `BOOL` stays `int32` (it isn't C's `bool`).
  - The `W` functions are the ones bound.
  - Parameter labels come from the header's names, with the Hungarian prefix dropped (`lpClassName:` becomes `className:`).
  - Names that collide with bob keywords are renamed, and the tool reports it.

**Language work it needs, staged:**
1. **Opaque pointer types.** A distinct named type per handle, one word, holding no reference count. **[Built 2026-11-29 (P12-02): `type HWND := opaque;`, never null like a pointer, with `HWND?` the nullable word C uses; no literals or arithmetic; `HWND fromValue: n` is unsafe and answers `HWND?`; `h value` is its bits. bobimport writes every handle so, used as `HWND?`, and `typedef HINSTANCE HMODULE;` as an alias. Semantics in docs/semantics.md.]**
2. **Strings into C, converted at the call.** A `string` argument to a parameter declared `@[cString: utf16]` (or `utf8`) is converted to a NUL-terminated temporary that lives until the call returns. Ownership stays clear and nothing leaks into safe code. **[Built 2026-11-29 (P12-03), with the encoding on the message rather than each parameter: an import's `string`/`string?` parameters convert, UTF-8 unless `@[extern: "C", strings: utf16]`. That needs no parameter-attribute syntax, and a C function uses one encoding. The temporary uses a 512-byte frame buffer, else the heap. An embedded NUL traps. Coming back: `string fromCString:`/`fromUtf16:` (with `count:`), lossy; `s utf16Count`. bobimport maps `const wchar_t*` parameters to `string?` (`rawStrings` opts out). See docs/semantics.md.]**
   - **Win32 is UTF-16; bob strings are UTF-8.** Only the `W` functions are bound (the user's call). The `A` functions convert to UTF-16 and call `W` anyway, even with the UTF-8 code page that Windows 10 1903+ allows, so they're only overhead.
   - **The conversion uses a stack buffer for short strings**, and the heap only for long ones, as the runtime's file paths already do (`MultiByteToWideChar`, `win64Io.cpp`).
   - **Coming back** (`GetWindowTextW`, directory listings), UTF-16 is converted to UTF-8.
   - **Windows allows ill-formed UTF-16** (unpaired surrogates, in file names for example). bob strings stay valid UTF-8, so these become U+FFFD by default, as `Console readLine` does. Such a name can't be handed back to Windows unchanged; an API that needs the exact round trip gets the raw UTF-16 as bytes. Rust's answer, WTF-8, is noted but not planned.
3. **Unions** as a record attribute (`@[union] record LargeInteger { …; }`), plain data only and read inside `unsafe`. **[Built 2026-11-29 (P12-04): every field at offset 0, size of the largest rounded to the largest alignment, `@[align:]` allowed. Reading a field needs unsafe; writing one, at any depth, doesn't, since nothing is read. `U field: v` creates one from one field, the rest zero. No `@[packed]`, `inherits`, `extends` or constants. bobimport binds C unions; a nameless member is left out when named fields cover it (`LARGE_INTEGER`), and unnamed member types are named `Record_field`. See docs/semantics.md "Unions".]**
4. **`--subsystem=windows`** and a `WinMain`-free entry: the runtime's entry stays the same, linked without a console. **[Built 2026-11-29 (P12-06): `/subsystem:windows` with the entry still `bobStart`. A GUI process has no standard handles, and writes to them fail quietly, so trap messages and leak reports are lost but harmless. Hosted programs only.]**
5. **Callbacks with context.** A `WndProc` is a capture-free block (§6.6 decision 6), and the window's state goes through `GWLP_USERDATA`. A small bob `Window` wrapper class shows the pattern.
6. **Later:** variadic calls, bit-fields, and COM interfaces (Direct2D, DirectWrite) as records of `cFunction`s with generated wrapper messages. **[Bit-fields built 2026-11-29 (P12-09): `@[bits: n] ready: uint32;` on a record field, MSVC layout, no address, a store that doesn't fit traps; bobimport binds them. See docs/semantics.md "Bit-fields".]** **[Variadic calls built 2026-11-29 (P12-09): `@[extern: "C", variadic: n]` on an import, with n fixed parameters and the rest passed with C's default promotions; one binding per use. See docs/semantics.md "Variadic C functions". COM remains: with `CINTERFACE`, the headers declare each interface as a struct whose `lpVtbl` points at a struct of function pointers, so bobimport can bind COM through that flat C form once calls through record fields of `cFunction` type are convenient.]** **[COM built 2026-12-02 (P12-19), from Microsoft's Win32 metadata rather than headers: the C headers don't say which parameter a method hands its object back through, which may be null, or an interface's GUID, and the SDK ships no IDL for Direct2D/DirectWrite. A `metadata Windows.Win32.winmd` manifest line makes bobimport read the ECMA-335 file with microsoft/winmd. Language: a handle may name a base (`type HBRUSH := opaque inherits HGDIOBJ;`, converting implicitly to it), handles take `extends`, an optional `cFunction` is called directly in unsafe code (nil traps), and a string passes to a text-pointer `cFunction` parameter. Each interface is a handle inheriting its base; its function table is a record of `[cFunction]?` in the module's implementation, and its methods are `@[unsafe]` wrapper messages in an `extends`, answering the object an `HRESULT` method hands back and failing with the `HRESULT`. `release` stays manual. `examples/direct2d` draws a window with Direct2D and DirectWrite text. See docs/bobimport.md "From the Win32 metadata".]** **[Owned 2026-12-24 (P21-02, D11): each interface also has a class (`D2D1Factory` for `ID2D1Factory`) whose `destroy` calls `Release`; the messages moved to it from the handle. Used or released on another thread it traps, unless the manifest says `anyThread`.]**

**Exit criterion:** a bob program opens a window with a message loop, paints text with GDI, and quits cleanly. It's built only from `import win32;` (a generated module) plus bob code, with no hand-written declarations and no SDK import libraries. **[Met 2026-11-29: `Import.Win32WindowProgram` runs bobimport on `examples/win32/win32.bobimport`, builds the module (its import libraries from the generated `.def` files) and `hello.bob` with `--subsystem=windows`, checks the PE subsystem, and runs it to a clean exit. Literal constants are now folded without the JIT, which took that binding (267 constants) from 91 s to 0.2 s.]**

**Binaries: `.lib` and `.dll`.**
- **Static libraries: built.** A `module` or `lib` unit compiles to a `.lib` plus its `.bobi` (§11.5).
- **Not yet:** a static `.lib` that C or C++ can link, which needs a generated C header for its exports and the runtime library alongside.
- **DLLs: planned, in two steps:**
  1. **A DLL with a C interface:** `bobc --dll` on a `lib` unit. Its `@[extern: "C"]` exports become the DLL's exports, `bobc` writes the import `.lib` and a C header for them, and the bob runtime is linked into the DLL. Only C types cross the boundary (§6.6), so each DLL's heap, classes and objects stay its own, and that's safe. This lets C, C++, C# or Python call bob code. **[Built 2026-11-29 (P12-07): `bobc --dll` on a lib or module writes `name.dll` (entered at the runtime's `bobDllMain`, exporting the unit's `@[extern: "C"]` messages with bodies), `name.lib` (lld-link's `/implib`) and `name.h` (`sema::writeCHeader`: the exports and the C types they use, laid out as bob does, including unions, packing and alignment). `platformTrapExit` moved out of `win64Entry.cpp` so a DLL links without a `bobMain`. See docs/semantics.md "DLLs with C exports".]**
  2. **bob-to-bob DLLs sharing objects**, so a program can load bob modules as DLLs and pass objects, strings and containers between them. This needs the runtime itself as a DLL (`bobrt.dll`), so there's one heap, one class registry, one leak report and one set of threads. The module interface would then say whether a module is linked statically or as a DLL. It's the larger change, and it waits until step 1 and a real need. **[Built 2026-11-29 (P12-08), stages 1 and 2, the user's calls: a DLL is never unloaded; the runtime is shared only when a program uses a bob DLL; plugins are found through a protocol; and both build-time linking and run-time loading are supported. `bobc --dll=bob` writes the DLL, its import library and a `.bobi` naming it; `import` links it at build time; `Library load:` and `classesImplementing:` load one at run time. Each image registers its own class registry range; selectors and protocols match by name across images; class objects cross through the import table. See docs/semantics.md "bob DLLs". Stage 3, a freestanding kernel that loads the same DLL files itself and supplies the runtime they link against, is tracker P12-20.]** **[Stage 3 built 2026-12-03 (P12-20), the user's call: the kernel resolves a DLL's imports from a table of the runtime functions it carries (`runtimeExports.inc`), mapping and relocating the image as the UEFI loader does, rather than a separate kernel-side runtime DLL, so there's one runtime image. `Library loadImage: bytes` (freestanding only) takes the file's bytes; a DLL may import another one loaded before it. docs/semantics.md "bob DLLs", docs/boot.md.]**

### 6.10 Vectors (SIMD) **[Decided and built 2026-11-29 (P12-23), the user's call]**
- **Built-in vector value types** `real64x2`, `real64x4`, `real32x4` and `real32x8`, lowered to LLVM fixed vectors. The name gives the lane type and count, so the width (128 or 256 bits) is in the type: no annotation says which instructions to use.
- **Element-wise operations:** `+ - * /`, with a scalar of the lane type (or one that widens to it) going to every lane (`v * 0.5`, `dt / v`); `negated`, `abs`, `sqrt`, `min:`, `max:`. Plus `sum`, `reciprocalSqrtEstimate` (SSE's `rsqrtps`, about 12 bits), the lanes (`v x … w`, `v at: i`), the halves of a 256-bit vector (`low`, `high`), and conversions between the vectors with the same lane count (`asReal64x4`). Made with `all:`, `x:y:`, `x:y:z:w:` or `low:high:`; `v: real64x2;` is all zeros.
- **The instruction set is a build choice, not a type annotation:** `bobc --cpu=baseline|v2|v3|v4|native` picks the target CPU (baseline x86-64 with SSE2 is the default, so programs run anywhere). A `real64x4` is one AVX instruction with `--cpu=v3` and two SSE ones without, with the same results. MMX is left out: 64-bit, integer only, replaced by SSE2, and gone from LLVM. **[macOS port]** `v2` to `v4` are levels of x86-64, so `--target=macos` (arm64) takes only `baseline` and, on a Mac, `native`.
- **Deferred:** integer vectors (`int32x4` …), comparisons and masks, lane shuffles, `at:put:`, and per-function targets with a run-time CPU check (`Cpu hasAvx2`) for one binary that picks its code path. Each is the same kind of addition when a program needs it.

## 7. Strings

### 7.1 Representation
- `string` is a value type (COW, ARC-managed buffer) whose **invariant is valid UTF-8**. Every constructor validates or is statically known valid (literals are checked at compile time).
- Small-string optimisation (≤ 15 bytes inline) is a later optimisation. **[Decided and built 2026-11-29 (P11-14), the user's choice:** a string is a 16-byte value, Swift and C++ style. Up to 15 bytes are held inline, with the count in the top byte; longer strings are a pointer to a shared buffer plus the count. Zeroed is `""`. Not chosen: a tagged one-word pointer with 7 bytes inline (too few for most keys), or keeping the layout and only fusing allocations. See docs/semantics.md "Strings" and docs/benchmarks.md.**]**
- Literals live in read-only data with an "immortal" refcount flag: no allocation, no refcount traffic. Short literals are now inline constants.

### 7.2 Views, no ambiguous length
`string` itself has no `size`, `length` or integer `at:`. You pick a view:
```
s bytes        # ByteView     : collection of uint8, read-only
s codepoints   # CodepointView: collection of char (Unicode scalars)
s graphemes    # GraphemeView : collection of string (extended grapheme clusters, UAX #29)

s bytes count; s codepoints count; s graphemes count;
```
- Indices are opaque per view (`string.index`), backed by byte offsets. You can't index with an int, except `s bytes at: n`, which is explicitly byte-oriented.
- Slicing (`s from: i to: j`) takes indices, so you can't split a codepoint.
- Grapheme segmentation and case mapping need Unicode tables. These are generated at build time from the UCD into compact tables in the runtime (a tool under `tools/unicodegen`).
- **[Decided]** Equality (`=`) and ordering (`<`) are byte-wise: a memory compare, which for UTF-8 is the same as codepoint order. Hashing is byte-wise too. Canonical equivalence is explicit: `a equalsCanonically: b`, `s normalized: NormalForm nfc`. Locale-aware collation is a library feature, not part of `<`.

### 7.3 Explicit, checked conversions only
```
s := string fromUtf8: bytes;          # [string?] or result type, fails on invalid input
s := string fromUtf8Lossy: bytes;     # replaces invalid sequences with U+FFFD
b := s toUtf8;                        # copies to an array of uint8
s := string fromUtf16: wideBuffer;    # Win32 interop
s withCString: { [p] ... };          # unsafe, NUL-terminated temporary
```
There are no implicit conversions between `string` and byte arrays or raw pointers. The runtime's Win32 layer converts command line and console IO between UTF-16 and UTF-8 (`GetCommandLineW`, `WriteConsoleW`/`WriteFile`).

---

## 8. Compile time execution

### 8.1 Semantics **[Built in phase 6, except synthesis and splicing]**
- `@[compiletime]` on a message makes it callable only at compile time. On a statement or expression, it is evaluated during compilation and the result is embedded as a constant.
- Compile-time code is ordinary bob, type checked like everything else. It may only depend on declarations already compiled (the compiler orders declarations by dependency, and cycles are errors).
- It can send messages to a `compiler` object exposing the semantic model: query types, fields, selectors, sizes; emit diagnostics; synthesise messages, classes and conformances. This is the hook for derive-style code generation (`printOn:`, equality, serialization) and static asserts.
```
@[compiletime] {
    if (Point meta size = 8) not {
        compiler error: "Point layout changed";
    }
}
@[constant] TABLE := self crc32Table;        # array of uint32, computed while compiling, embedded as data
```

### 8.2 Implementation **[Built in phase 6]**
JIT the compile-time code with LLVM ORC in the compiler process, linked against a *hosted* build of the runtime. That's the same codegen as runtime code, so the semantics are guaranteed identical. An AST interpreter would be a second implementation of the language to keep in sync.
- Sandbox: compile-time code gets no filesystem/network access except through `compiler` (for example `compiler readFile:` relative to the module, recorded as a build dependency).
- Values crossing from compile time to runtime must be serialisable: primitives, records, strings, arrays, dictionaries of those. Class instances that are *not* pure data are an error.
- Cross-compilation: compile-time code runs for the host. Target-dependent queries (`pointerSize`) go through the built-in name `Target` (semantics.md "Target"), which replaced the planned `compiler target`.

### 8.3 Compile-time reflection: `meta` **[Decided]**
Every variable, field, parameter, expression and type can be queried at compile time, in the spirit of C++26 static reflection (P2996, `^^x` / `std::meta::info`). In bob it's a message, `meta`:
```
p: Point;
p meta typeName          # "Point"
p meta size              # 8         (bytes; = sizeof)
p meta alignment         # 4
p meta name              # "p"       (the variable's own name)
p meta type              # the Point type itself, as a compile-time value
Point meta fields        # [x, y]    (field infos: name, type, offset, size)
Point meta messages      # message infos: selector, parameter types, return type
ff meta elementType      # the element type of a container
```
Rules:
- `meta` is a reserved unary message. It is *always* evaluated at compile time, on any receiver: primitives, records, classes, containers, and types themselves. It never conflicts with a user's own `size`/`name` messages, because those don't go through `meta`.
- The result is a compile-time constant. It can go anywhere a constant can: array sizes, `@[align: p meta size]`, conditions inside `@[compiletime]` code, and string literals.
- **Zero runtime cost.** No metadata goes into the binary unless code *uses* a `meta` result at runtime (for example storing `p meta typeName` in a variable embeds only that string). That's why it isn't gated by the runtime reflection levels of §9. The normal access rules still apply: `meta fields` outside a class lists only public fields.
- **Compile-time iteration and splicing** (the C++26 `template for` / `[: r :]` equivalent). A `@[compiletime]` loop over meta info is unrolled. A field or message info used as a send argument resolves statically, so derive-style code costs nothing:
  ```
  msg printOn: s:Stream {
      @[compiletime] (self meta type fields) do: { [f]
          s print: f name; s print: " = "; s print: (self fieldAt: f) printString;
      };
  }
  # unrolled to: s print: "x"; ... (self.x) printString; s print: "y"; ...
  ```
- `meta` and the `compiler` object (§8.1) share one underlying semantic-model API, which is also the one exposed to Python (§11.4).

---

## 9. Reflection with security levels

**[Decided]** Four levels, each a superset of the one before. What a level emits is all that exists in the binary, which matters for size and for attack surface.
| Level | Name | Emitted | Grants |
|---|---|---|---|
| 0 | `none` | Only what dispatch needs (vtables, itables); no name, no method table | `obj class`, `=` on classes |
| 1 | `identity` | Class name, superclass, the selector list | `name`, `superclass`, `isKindOf:`, `respondsTo:` |
| 2 | `introspect` | Public field and message names, signatures, field offsets and types, protocol list | Enumerate them; read public fields |
| 3 | `invoke` | The method table's `.msgSend` thunks, construction by name | `perform:`, write public fields, `new`, `Class named:` |

There is no `privileged` level: reflecting on private members breaks encapsulation, and a debugger uses debug info. If it's ever needed it comes back as a separate right, not a fifth level.

- **Default `introspect`.** Names of classes, fields and messages are what application-level reflection needs: property inspectors and GUI designers in the Delphi style, serializers, scripting bridges (Python). Private members never appear at any level.
- **Where the level is set:** per class with `@[reflect: invoke]`, per unit on the module/program header (the default for its classes), and a program-wide cap at build time (`--reflect-max=none` for firmware). The cap lowers what's emitted; a class that explicitly asked for more gets a warning.
- **Everything goes through the class object.** `obj class` is a `Class`, a plain value (a pointer to the class's static descriptor, never reference counted). `Button class` names one directly.

```
c := obj class;
c name                              // string ("" for a class emitted at `none`)
c superclass                        // Class?
c isKindOf: Shape class             // bool
c respondsTo: "area"                // bool
c fields                            // array of: FieldMeta {name, typeName, offset, size} (introspect)
c messages                          // array of: MessageMeta {selector, argumentTypes, resultType} (introspect)
c protocols                         // array of: string (introspect)
w: int32 := c get: "width" of: obj  // read a public field (introspect)
c set: "width" of: obj to: 5i32     // invoke
n: int64 := c perform: "scale:" on: obj with: 2i64  // invoke; up to three with:
b: Button := c new                  // invoke
Class named: "ui.Button"            // Class? (invoke): qualified, or a bare name only one class has
c qualifiedName                     // "ui.Button" (introspect)
```

- **[Decided] Records, not names.** `c fields` gives the same `FieldMeta` that compile-time `T meta fields` (§8.3) gives, so one type serves both, and a property inspector gets a field's type and offset without a second query. `c messages` gives a `MessageMeta` per message. **[Built in phase 8b]**
- **Typing at the call site.** `get:of:` and `perform:` take their argument types from the argument expressions and their result type from context (the declared variable, the parameter it's passed to). It's checked against the stored signature at runtime and traps on a mismatch. When the selector is a literal and the class is known statically, the check is done at compile time instead.
- **[Decided] Qualified names.** `Class named:` takes the fully qualified name, the declaring unit's dotted name then the class (`"kernel.mm.Allocator"`). Once namespaces are analysed, they'll sit between the two. A bare name works when exactly one class in the program has it; when it's ambiguous or unknown the result is nil. **[Built in phase 8c]**
- **The Reflector is a build-time switch.** Code that *acts* through reflection (`perform:`, `set:of:to:`, `new`, `Class named:`) only links into a program whose `main` declares a `Reflector` parameter (`msg main: r:Reflector -> int32` or `msg main: args:array reflector: r:Reflector -> int32`). A module that uses them records it in its interface, so a program can see what a library needs and refuse it. Reading (`identity`, `introspect`) needs nothing.
- `obj isOnStack` (bool) is a query on the object, not on its class: whether escape analysis put it in a stack frame.
- Reflection is the main consumer of Tier-3 dispatch (`bob_msgSend`) and the tracked allocator metadata.
- **[Decided]** There are no symbol literals. Selectors and names are passed to reflection as strings: `obj respondsTo: "toString:isFat:"`, `r perform: "count" on: obj`. When the argument is a string literal, the compiler validates it at compile time and pre-interns the selector, so it costs the same as a symbol. Non-literal strings are interned at runtime.

---

## 10. Runtime

### 10.1 Constraints (from scratch-lang)
- Not linked to the MSVC CRT: `/NODEFAULTLIB`, `/GS-`, no C++ exceptions or RTTI in the runtime, custom entry symbol (`bobStart`) that calls `Runtime_init` → `main:` → `Runtime_terminate` → `ExitProcess`.
- The runtime provides what LLVM/MSVC codegen may call implicitly: `memcpy`, `memmove`, `memset`, `memcmp`, `_fltused`, `__chkstk` (needed for frames > 4 KB on Windows, in asm), and later 128-bit int helpers (`__divti3`, etc.) and float math (`sqrt` intrinsic is fine; `pow`, `sin` and friends need our own implementations or a vendored libm subset).
- Imports only `kernel32`, listed in `kernel32.def` (§11.2). The runtime parses the command line itself (`GetCommandLineW` + its own splitter), so it doesn't need `shell32`'s `CommandLineToArgvW` the way scratch-lang did.
- **[Ports]** The same holds on the other systems, with the system's C library in `kernel32`'s place, as the only way into the OS: `libc.so.6` on Linux (LD1, §11.7) and `libSystem` on macOS (MD3, §11.8). In a link a stub made from a list stands in for each (`platform/linux/libc.map`, `platform/macos/libSystem.tbd`), as the import library made from `kernel32.def` does.
- **[Built 2026-12-31, P34-07]** Large frames are probed on every target. On Windows LLVM calls `__chkstk`, as above; for Linux and macOS the probe is in the function's own code (`codegen/stackProbes.cpp`). See §13, "Stack overflow".

### 10.2 Structure
```
src/runtime/
  include/     bobRuntime.h: the C ABI that generated code calls
  core/        OS-independent: objects (ARC, classes, witness tables, msgSend's slow path), strings and Unicode
               (tables generated), arrays, tables (dictionary, hashtable, set), C strings, io, tasks, waiting on a
               word, locks, executors, thread-locals, error traces, traps
  platform/    platform.h (the OS contract), classRegistry.h, common/ (the page heap, the class registry's ends in
               COFF, the stack overflow trap, and a debug heap and a malloc heap that no build uses yet), win64/
               (entry, console, files, memory, threads, DLLs, the hash seed, kernel32.def, msgSend.asm, chkstk.asm),
               linux/ (the same over libc, with libc.map and the stub, msgSend.S), macos/ (over libSystem, with
               libSystem.tbd, msgSend.S), freestanding/ (Platform hooks, the PE loader)
  hosted/      the runtime inside bobc, for compile-time code
  crt/         memcpy/memset/memmove/memcmp, _fltused
  linux/       the Linux runtime as a CMake project of its own, built with clang, and its tests
  macos/       the same for macOS
```
- The core reaches the OS only through `platform/platform.h` and `bobRuntimeWrite`, and compiler intrinsics only through `core/atomics.h` and `core/intrinsics.h`. What a new platform implements, and where the compiler assumes Windows x64, is listed in `docs/porting.md`.
- Written in a freestanding subset of C++20 (templates, constexpr; no STL, exceptions or RTTI), exposing a C ABI (`bob_*` functions) to generated code.
- Type descriptors and runtime structs that the compiler must agree on live in one header, `src/shared/abi.h`, used by both compiler and runtime. That fixes scratch-lang's duplicated enum.

### 10.3 Console, File and Clock **[Decided 2026-11-28, built]**
```
Console printLine: "hello";
text := File readText: "config.txt" ifFailed { [e] return 2; };   # e: IoError
log := File open: "big.log" mode: FileMode read ifFailed { [e] … };
n := log readInto: buffer ifFailed { [e] 0 };                     # no allocation
ns := Clock nanosecondsToRun: { work };
```
**Decisions**
1. **Built-in names, no new syntax.** `Console`, `File` and `Clock` are built-ins like `Cpu`. A unit's own declaration of the same name wins.
2. **Errors without exceptions.** A failing operation fails with an `IoError` enum value through the general error handling (§5.6 item 4, built 2026-11-29 as P11-04): `ifFailed { [e] … }` on the send, or the message's `error { [e] … }` section. Nothing traps. The earlier plain forms that answered an optional (or `bool`) were dropped (the user's call, 2026-11-29): under the general rules an unhandled failing send is an error, and keeping them would make one send mean two things depending on whether the message has an error section.
3. **`File` is an ARC object** that closes its handle on its last release, so closing is deterministic like RAII. `close` does it early, and operations on a closed file fail with `closed`.
4. **No allocation on the streaming path.** `readInto:` and `write:` take fixed byte arrays and slices. `readText:`, `readBytes:` and `write:to:` are the convenient whole-file forms.
5. **Strings stay valid UTF-8.** `readText:` fails with `invalidUtf8`; `Console readLine` replaces bad bytes with U+FFFD.
6. **The OS work is behind `platform.h`:** open, read, write, seek, size, close, standard input, and two clocks. A port implements them once (`docs/porting.md`). Freestanding programs get `Console` through the `write:` hook and `Clock` through an optional `nanoseconds` hook. `File` needs an OS (`sema.platformHosted`).

As built: `semantic/analyzerIo.cpp`, `codegen/codegenIo.cpp`, `runtime/core/io.cpp`, `platform/win64/win64Io.cpp`, and since the ports `platform/linux/linuxIo.cpp` and `platform/macos/macosIo.cpp`. Semantics in `docs/semantics.md`; benchmark against `fstream` and `fopen`/`fread` in `docs/benchmarks.md`.

| | Errors | Whole file | Streaming | Monotonic clock |
|---|---|---|---|---|
| Rust | `Result<T, io::Error>` | `fs::read`, `fs::read_to_string` | `File` + `Read::read(&mut [u8])` | `Instant::now()` |
| Go | `(value, error)` | `os.ReadFile` | `f.Read(buf)` | `time.Now()` (monotonic reading) |
| C++ | exceptions or `error_code` | none (streams) | `fstream`, `fread` | `steady_clock::now()` |
| Smalltalk (Pharo) | exceptions | `contents` | `readStream` | `Time millisecondsToRun: [ … ]` |
| **bob** | `ifFailed { [e] }` or an optional | `readText:`, `readBytes:` | `readInto:` | `Clock nanoseconds`, `nanosecondsToRun:` |

Sources: [Rust std::fs](https://doc.rust-lang.org/std/fs/index.html), [Rust Instant](https://doc.rust-lang.org/std/time/struct.Instant.html), [Go os.ReadFile](https://pkg.go.dev/os#ReadFile), [Go monotonic clocks](https://pkg.go.dev/time#hdr-Monotonic_Clocks), [C++ steady_clock](https://en.cppreference.com/w/cpp/chrono/steady_clock), [Windows high-resolution time stamps](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps), [clock_gettime](https://man7.org/linux/man-pages/man2/clock_gettime.2.html).

`IoError` and `ifFailed { }` are now a case of the general error handling (§5.6 item 4).

### 10.4 Concurrency **[Decided 2026-11-28; stages 1–6 built; `@[spinLock]` and deferred work built with §6.8 decision 8]**
```
t := { self crunch: chunk } start;                 # runs on another thread; a Task, returned at once
r := t wait;                                       # waits for the result
r := t wait: 500 milliseconds ifTimedOut: { 0 };   # or the block's value (or it leaves)
maybe := t wait: 2 seconds;                        # plain form: nil on timeout

Tasks run: { [group]                               # structured: waits for every task started in it
    for c in chunks { group start: { self crunch: c }; }
};

@[async] msg fetch: url:string -> string { … }     # sending it starts it and answers a Task
@[shareable] class Cache { … }                     # its messages run one at a time; other tasks' sends queue

class Stats {
    @[atomic] hits: int64;                         # hits add: 1; reads and := are atomic
    @[mutex] totals: Totals;                       # totals use: { [t] … }; totals waitUntil: { [t] … } then: { [t] … }
}
slots := Semaphore count: 4;                       # slots use: { … }
```
**Decisions** (each one was taken with the user, one at a time)
1. **Starting work: `{ … } start` → a `Task`; `t wait` → its result.** Not `fork`, which reads as Unix `fork()`; not `spawn`/`join`, which are jargon. `{ … } value` still runs a block in place, so the two can't be confused.
2. **No function colouring.** There is no `await`. `@[async]` on a message makes a send start it and answer a `Task`; the caller decides when to `wait`. `wait` blocks the calling thread. Later the runtime can make `wait` inside a task suspend a lightweight task instead of an OS thread (as Go's goroutines and Java's virtual threads do) without any source change.
   - **The send is marked: `async` (decided 2026-12-12, D8.1, the user's call; built 2026-12-12, P19-06: `sema.asyncUnmarked` and `sema.asyncMark` with fix-its; the repository is converted).** A send of an `@[async]` message is written with the prefix word `async`: `first := async account withdraw: 20;`. Without it the send is an error with a fix-it that adds it; `async` before a plain send is an error too, so it never means "start this on the pool" (that is `{ … } start` or `pool start:`). It's a prefix because a postfix word would parse as a unary send to the last argument. It marks where the scheduling changes, so a reader can tell `withdraw:` (queued, answers a `Task`) from `deposit:` (runs now) without looking up the declaration. Sends to `self` that are queued (§10.4 item 6) take it too. If D10 brings a call-site prefix for failures, `async` goes outermost, since the failure belongs to the `wait`, not the send.
   - **Why this isn't colouring.** Swift and Python split programs in two because the *waiting* side is marked and only allowed in an async function, so the colour spreads up through every caller's signature. `async` marks the *starting* side, as Go's `go f()` does. Two rules keep it that way: `async` at a send requires nothing of the enclosing message (no declared effect, nothing inherited by callers), and waiting is never marked (no `await`; `wait`, `wait:` and `wait:ifTimedOut:` stay ordinary messages that work anywhere).
3. **Timeouts are values.** `wait: d` answers an optional; `wait: d ifTimedOut: { … }` takes the block's value. A timeout doesn't stop the task: it keeps running, and can be waited for again. `t isDone` polls. Cancelling is a separate, cooperative feature, to be designed later.
4. **`Duration`** is a distinct `int64` of nanoseconds, made by unary messages on integers: `n nanoseconds`, `microseconds`, `milliseconds`, `seconds`. `d asNanoseconds` gets the number back. A bare number can't be passed as one by mistake.
5. **Data-race freedom, inferred.** Only *shareable* things cross between tasks: values (numbers, strings, containers and records of shareable things, which are copy-on-write with atomic counts), `Task`s, `Duration`s, `@[shareable]` objects and, later, immutable objects. A started block may read captured variables (it gets a copy) but not assign them. Capturing or passing a mutable class instance is an error that says how to fix it. This is Swift 6's `Sendable` and Pony's guarantee, but without annotations.
6. **`@[shareable]` classes** (not `@[actor]`, which is jargon; not `@[shared]`, which suggests shared memory). Their messages run one at a time, in the order they're sent. The object's fields are only ever touched by one task at a time, with no locks to forget. **[Send semantics decided 2026-11-28]**
   - **A plain message is an ordinary call.** It runs on the caller's thread and answers its result directly (no `Task`, no `wait`). If another task is inside the object at that moment, the caller first waits for that message to finish. Uncontended, this costs one atomic instruction. Without the wait, two threads could change the fields at once.
   - **An `@[async]` message** is queued on the object and answers `Task of: R` at once. Shareable classes are the one place `@[async]` instance messages are allowed.
   - **Plain and `@[async]` messages share one order.** On `b2 hello; b2 goodbye`, `goodbye` starts only after `hello` finishes.
   - **Sends to `self`** inside the object's own messages are direct calls.
   - **The send's type depends only on the declaration, never on where it's sent from**, so there's no colouring. Not chosen: every outside send answering a `Task`, which puts `wait` at nearly every use.
   - **Hazard:** two shareable objects that call each other synchronously at the same time can deadlock. It's documented; a runtime check may come later.
   - **Later optimization:** an object the compiler proves never reaches another task can skip the check. The meaning is the same either way.
   - **What crosses in or out must be shareable:** the parameters and result of every *public* message (checked at the declaration; private messages, §4.3, are unrestricted because only `self` can send them), and required fields set by the constructor. Otherwise the sender could keep a reference to what it passed in and change it while another task uses it. Fields the object creates itself can be any type.
   - **Public fields are read-only from outside [decided 2026-11-28].** `c count` takes its turn like a message and answers a copy. `c count: 5` from outside is an error that points to writing a message: `c count: c count + 1` would be two turns, and another task's update in between would be lost. A public field's type must be shareable. Inside the object's own messages, fields are used directly. Swift actors do the same. Not chosen: no public fields at all (a getter for every read), or full accessors (the lost update).
   - **Shareable covers the whole class chain [decided 2026-11-28].**
     - A shareable class's base must be shareable, or it has none. An ordinary base's messages assume nobody else is inside the object, and they're compiled once for every subclass, shareable or not.
     - A subclass of a shareable class is shareable automatically.
     - The check is in the receiving message: each message of a shareable class takes the turn on entry and gives it up on every exit. Each has an unchecked entry for sends to `self` and `super`. So upcasts, protocol-typed references and sends from blocks can't bypass the check.
     - To share an ordinary class, wrap it: a shareable class holds it in a private field.
   - **Re-entry traps [decided 2026-11-28].**
     - A send that comes back into an object on the thread already running one of its messages (A → B → A) is a runtime trap. It names both messages and suggests making the callback `@[async]`. The lock word records the owning thread, so the check costs nothing uncontended.
     - Sends to `self`/`super` use the unchecked entry and are unaffected.
     - Not chosen: reentrant (Java), which lets a message see the object half-updated; or a silent deadlock.
     - Cross-thread cycles (A waits on a `Task` whose body sends to A) are ordinary deadlocks. A debug-build wait-for graph check is future work.
   - **Extensions [decided 2026-11-28].** A shareable class in the same unit takes its extensions as its own messages. An extension of an *imported* shareable class is outside code by default:
     - it takes no turn of its own, and each send or public-field read it makes takes one;
     - writing a public field from it is the read-only error;
     - it can be `@[async]`.
     
     The author's invariants stay the author's, and no unchecked entries are exported. A multi-send extension isn't atomic; one-step work belongs in the class.
     - **`@[shareable, extensionsInside]`** (a second attribute; an error without `shareable`): the author lets every extension run inside the object's turn, as Swift does. Extensions can then write public fields (never private ones) and send to `self` directly, and the module exports the unchecked entries for them.
     - Subclasses inherit the setting. The extender can't switch it on: only the author knows whether the public fields have invariants. `internal` was considered and rejected, because it reads as the Swift/C# access level.
   - **`@[async]` sends to `self` are queued [decided 2026-11-28].**
     - `self refresh` answers a `Task` and runs after the current message, keeping the order.
     - Waiting on such a `Task` inside the object can never finish. It traps at runtime, because a queue's `Task` records its object and `wait` checks the objects the thread holds. The obvious case in one message is `sema.waitOnOwnQueue` at compile time.
     - Not chosen: running `self` async sends directly, which would give the same expression two meanings.
   - **No turn is taken by** class-side messages, `init` (the object isn't shared yet) or the last release.
   - **Queued `@[async]` messages run on the default pool,** with one pool task draining an object's queue at a time.
   - **Interrupt handlers can't send to a shareable object [decided 2026-11-28]** (`sema.interruptCannotWait`). The interrupted thread may hold the object, and it can't finish until the handler returns. An `@[async]` send would allocate and lock. The rule is the same under every profile.
     - **Direction for stage 6 (VMS-style):**
       - **Superseded by §6.8 decision 8** (2026-11-28): handlers belong to objects, and deferred work is a `@[deferred]` message with no arguments, queued at most once.
       - **The main answer is a deferred send,** like a VMS fork block, a Windows DPC or a Linux bottom half. An `@[async]` send from a handler would copy its arguments into a pre-reserved slot, push lock-free onto the object's queue and answer nothing. It runs once the interrupt has returned and the object is free. It needs something to drain the queue under the freestanding profile.
       - **The fallback is holding the object with interrupts masked**, VMS `$SETAST`/IPL and `spin_lock_irqsave`, as the `unsafe` `@[spinLock]` form. Not chosen: an ordinary base with checks only on overrides, which inherited messages would bypass (Java's `synchronized` pitfall).
7. **Low-level primitives own what they protect and are used through blocks.** They are storage attributes, like `@[weak]`:
   - `@[atomic]` on integer, `bool` and pointer fields or captured locals. Reads are atomic loads and `:=` is an atomic store. `add:`, `compare:swap:` and `exchange:` read-modify-write. `x := x + 1` on one is an error pointing to `add:`.
   - `@[mutex]`: the field can be reached only inside `use: { [v] … }` or `waitUntil: { [v] cond } then: { [v] … }`. The lock is released on every exit, including `return` and `break`, and the block parameter can't escape. The condition variable is built in: the runtime re-checks the condition, so there are no lost wake-ups and no `if`-instead-of-`while` bugs.
   - `@[spinLock]` is the kernel form: `unsafe`, with the interrupt-handler rules.
   - `Semaphore count: n` with `use:` (and `acquire`/`release`) is a class, because it guards a number of uses rather than data.
   - Not parameters, results or container elements, which would copy them. Share them inside an object.
   - **How such an object crosses [decided 2026-11-28]: inferred.** A class whose every field, inherited ones included, is `@[atomic]` or `@[mutex]` is shareable, with no attribute. Its messages run on many tasks at once and take no turn; the fields can only be reached through atomic operations and `use:`. One plain field left makes passing the object to a task the usual `sema.notShareable`, naming the field. Not chosen: an explicit class attribute (`@[concurrent] class`), or allowing the fields only inside `@[shareable]` classes with turn-skipping messages.
   - **A `@[mutex]` field holds values only [decided 2026-11-28]:** anything already shareable (numbers, strings, containers, records, optionals, `@[shareable]` objects). Whatever leaves `use:` is then a copy, so nothing needs an escape check. Ordinary objects behind a mutex may come later, with escape checks on everything reached from the block parameter.
8. **The runtime builds on threads plus a word to wait on, behind `platform.h`** (an event per task until 2026-12-28). Windows: `CreateThread` and `WaitOnAddress`. Linux: `clone`/pthreads and futexes (as built, LX-08: pthreads and a futex). macOS (MX-02): pthreads and `os_sync_wait_on_address`, which is why 14.4 is the oldest macOS (MD2, §11.8). Once a second thread exists, the method caches take a lock; a single-threaded program pays one predictable branch. The allocator gives each thread its own heap (2026-11-29), so allocating takes no lock at all.
9. **Where tasks run [decided 2026-11-28].** No `Thread` class.
   - **`start` (also `group start:` and `@[async]` sends)** queues on a default pool with one worker per processor, started on first use. A pool worker that blocks in `wait` is replaced while it waits, as .NET's pool and Go's scheduler do. So a task waiting for another queued task can't starve the pool.
   - **`{ … } startOnNewThread`** gives a task a thread of its own, for long or blocking work (.NET's `LongRunning`, Tokio's `spawn_blocking`). **Built.** `startOnNewThread: (ThreadOptions name: …)` sets its name, stack, priority, processors and COM apartment (P26-02).
   - **`TaskPool threads: n` [decided 2026-11-28].** A program can make its own pools, to cap how many tasks run at once or to keep blocking I/O off the default pool. `pool start: { … }` follows the same capture rules as `start` and answers a `Task`. Each pool is first in, first out, so `threads: 1` runs its tasks one at a time, in the order they were started. A `TaskPool` is shareable, so it can be passed to tasks. **Built.** Two calls made while building it:
     - Unlike the default pool's, its workers aren't replaced while they block in `wait`, since that would break the cap and the one-at-a-time order. So a task waiting for one queued behind it on a full pool can deadlock. The certain case, a one-thread pool, traps (`waitOnOwnPool`).
     - Dropping the last reference runs the tasks already queued, then the workers leave.
   - **Groups and pools [decided 2026-11-28]: both forms.** `Tasks run: { … } on: io` sets the pool for every task the group starts, with less typing. `group start: { … } on: pool` picks the pool for one task, overriding the group's, so one group can read on `io` and parse on the default pool. Without either, tasks go to the default pool. Leaving the block waits for all the group's tasks, whatever pools they ran on. **Built.**
   - **`@[async]` always uses the default pool [decided 2026-11-28].** To run the work elsewhere, leave the message plain and start it yourself: `io start: { self fetch: url }`. Not chosen: `@[async: io]`, which would need pools to be globals that exist before the program runs, or a per-object `runOn:`. Both are a second way to say what `pool start:` already says.
   - Measured: 20,000 tiny tasks take 42 ms on the pool and 570 ms with a thread each.

**Stages:**
1. Threads, `Task`, `start`/`wait`/timeouts, `Duration`, and the capture check for started blocks (**built**).
2. `Tasks run:` (**built**). The block is inlined, and its value is the send's value. The group parameter can only start tasks (`group start: { … }`, same rules as `start`) directly in that block. It can't be stored, passed or captured. Every way out of the block waits for the group's tasks: the end, `return`, `break` and `continue`.
3. `@[async]` (**built**). It applies to messages on the program, class-side messages, and extension messages on values. A send answers `Task of: R` at once and runs the body on its own thread with copies of the arguments. Receivers, arguments and the result must be shareable. On an instance message of a class it is `sema.invalidAsync` until `@[shareable]` (stage 4) gives objects a safe way to be used from another task.
4. `@[shareable]` (**built**, as decision 6 describes; details in `docs/semantics.md`).
   - **Implementation choice:** a send through a class type is checked at the call site, because the whole-chain rule means the static type always says whether the object is shareable. Protocol witness entries and `perform:` reach turn-taking thunks.
   - **Also decided while building:**
     - a shareable class defines each protocol message itself rather than adopting a default;
     - `@[async]` must match across overrides and can't meet a protocol requirement;
     - reflection lists no fields of a shareable class.
5. The full sharing check, including message arguments and results. An audit found every crossing already checked by stages 1 to 4 except one:
   - **`copy` of a shareable object [decided 2026-11-28].** The generated `copy` shares reference fields, so a copy and its original, each with its own turn, could change the same ordinary object in a private field at once.
     - `copy` stays when every field (inherited ones too) is shareable.
     - When the receiver's class has a field that isn't, `x copy` is a compile error naming the field.
     - When only a subclass adds one, the compiler can't see it from the call, so that subclass's `copy` traps at runtime.
     - Not chosen: no `copy` for shareable classes at all (Swift actors), or re-creating such fields with their defaults in the copy, which would silently drop state.
     - **Built**, with `sema.shareableCopy` and the `shareableCopy` trap. The container wording was improved too ("its elements can't be shared: …").
   - **Checked and found sound:** started blocks (bare fields and `self` count as capturing `self`), optionals and containers of objects, construction (only public fields can be passed, and they must be shareable), and `copy` from outside, which takes the object's turn. There are no mutable globals.
   - **Still open, as features rather than holes:** shareable protocols (a protocol whose implementers must all be shareable, so its values could cross) and immutable objects (decision 5's "later").
6. `@[atomic]`, `@[mutex]`, `@[spinLock]` and `Semaphore`.
   - `@[atomic]`, `@[mutex]` (with `use:` and `waitUntil:then:`), `Semaphore`, and classes made shareable by them are **built** (details in `docs/semantics.md`).
   - **My own calls while building:**
     - `@[atomic]` is on class fields only. The decision's "captured locals" was dropped, because a started block gets a copy of what it captures.
     - `add:`/`subtract:` answer the new value and trap on overflow.
     - Enums are allowed as atomic.
     - A class needs at least one protected field to count. An empty class would otherwise force every subclass to protect its fields.
     - The fields aren't allowed in `@[shareable]` classes.
     - Every unlock wakes the `waitUntil:` waiters.
     - Waiting with no other task running traps (`waitAlone`).
     - Taking a lock the thread holds traps (`lockReentry`).
     - `copy` copies mutex values under their locks.
   - `@[spinLock]` and deferred work from interrupt handlers were settled and built as §6.8 decision 8 (P9-22).

| | Model | Colouring | Data races | Async message | Mutex owns data |
|---|---|---|---|---|---|
| C# | `async`/`await`, `Task<T>` | yes | possible | `async` method | no |
| Swift | `async`/`await`, actors, `Sendable` | yes | prevented (Swift 6) | actor methods | no |
| Go | goroutines, channels | no | possible | `go f()` | no |
| Rust | threads, `async`, `Send`/`Sync` | yes (async) | prevented | `async fn` | yes (`Mutex<T>`) |
| Pony | actors, reference capabilities | no | prevented | behaviours (`be`) | n/a |
| Ada | tasks, protected objects | no | prevented for protected data | entries | yes |
| **bob** | `start`/`wait`, `@[async]`, `@[shareable]` | no | prevented, inferred | `@[async] msg` | yes (`@[mutex]`) |

Sources: [Pony actors](https://tutorial.ponylang.io/types/actors.html), [Swift concurrency](https://docs.swift.org/swift-book/documentation/the-swift-programming-language/concurrency/), [Sendable](https://developer.apple.com/documentation/swift/sendable), [Rust Send and Sync](https://doc.rust-lang.org/nomicon/send-and-sync.html), [Rust Mutex](https://doc.rust-lang.org/std/sync/struct.Mutex.html), [Go concurrency](https://go.dev/doc/effective_go#concurrency), [JEP 444 virtual threads](https://openjdk.org/jeps/444), [C# async](https://learn.microsoft.com/en-us/dotnet/csharp/asynchronous-programming/), [What color is your function?](https://journal.stuffwithstuff.com/2015/02/01/what-color-is-your-function/), [Ada protected objects](https://learn.adacore.com/courses/intro-to-ada/chapters/tasking.html#protected-objects), [WaitForSingleObject](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject), [futex](https://man7.org/linux/man-pages/man2/futex.2.html).

---

## 11. Compiler architecture

### 11.1 Pipeline
```
source → Lexer → Parser → AST
       → Sema (bob's core first, then the unit: names, types, generics, protocols, class hierarchy, escape, effects)
       ↔ CompileTime (ORC JIT; interleaved with Sema by dependency order)
       → Typed AST with resolved sends (tier + target per send)
       → [later] BIR: mid-level IR with explicit ARC ops, for ARC optimisation & devirtualisation
       → LLVM IR → LLVM opt → object file
       → lld-link (+ bobrt.lib, kernel32.lib) → .exe
         (for Linux: ld.lld, libbobrt.a and the libc stub; for macOS: ld64.lld, libbobrt.a and libSystem.tbd)
```
**[Proposed]** Lower the typed AST straight to LLVM for the early phases. Design the typed AST's send annotations so a BIR (in the spirit of Swift SIL) can be inserted later, once ARC optimisation becomes the bottleneck.

### 11.2 Linking
Drive `lld-link` (ships with LLVM) instead of MSVC `link.exe`.
- **[Decided]** Import libraries are generated, not taken from the SDK. `src/runtime/platform/win64/kernel32.def` lists every OS function the runtime imports. At build time `llvm-dlltool` turns it into `kernel32.lib`, and `bobc` links against that. The `.def` file is the runtime's entire, reviewable dependency on Windows. The toolchain needs only LLVM + bob.
- **Fallback:** if a generated lib is missing or `llvm-dlltool` fails, `bobc` falls back to the Windows SDK import libs (found via `vswhere`/registry), or to a path given with `--sdk-lib-path`. As built, it looks in `--sdk-lib-path=` first, then in the newest SDK under `C:/Program Files (x86)/Windows Kits/10/Lib`; it doesn't ask `vswhere` or the registry.
- User code that calls other Win32 APIs through `@[extern: "C"]` either adds its own `.def` file to the build (`bobc --import-def user32.def`) or links an SDK lib. **[Built 2026-11-29 (P12-05), without a flag: a `.def` is an input like an `.obj` (`bobc app.bob user32.def`), and `@[links: "user32"]` on a unit names its libraries. bobc makes each import library in process (LLVM's COFF import-library writer, no `llvm-dlltool` at run time), from a `.def` input or one beside the source, else finds a `.lib` (module paths, then the SDK). Interfaces keep a module's links, so its importers link them. See docs/semantics.md "Import libraries".]**
- **[Ports]** For Linux `bobc` drives `ld.lld`, and for macOS `ld64.lld`, which also signs the program (MD3, §11.8). `--linker=` names another one, and `--runtime-dir=` says where the target's runtime is. Where `@[links:]` looks is one rule for every system (LD6, §11.7).

### 11.3 Diagnostics
Errors carry a stable code, file/line/column ranges, notes and, where the fix is known, fix-its (`bobc --fix`); `--diagnostics=json` writes them for tools. `--warnings-as-errors` makes every warning an error (P33-10). `--explain-dispatch`, `--explain-effects`, `--explain-generics`, `--dump-ast` and `--dump-llvm` are flags on `bobc`. (Per CLAUDE.md, these are product features of the compiler, not test hooks. Tests live in `bobTests`.)

### 11.4 Scriptability (Python)
The semantic model (modules, types, classes, messages, send sites) is designed so it can be exposed to Python later (nanobind/pybind11) and to compile-time bob code through `compiler`:
- Nodes live in per-module arenas with stable integer IDs. Cross-references use IDs or handles, not raw owning pointers.
- Plain accessors, no deep template APIs on the public surface.
- One "query" API that both Python and `compiler` bind to.
- **Built (phase 10):** the query API is `src/semantic/query.h` (a `Session` owning one analyzed unit). The `bob` Python module (`src/python`, pybind11) wraps it read-only, and `docs/python.md` documents it. Compile-time code's `meta` and `compiler` still use their own path through code generation; moving them onto `query.h` is left for when they need more of the model.

### 11.4a Tooling **[Decided]**
The lexer, parser and AST are a separate library, `bobSyntax`, with no LLVM dependency, so tools for bob code (formatters, linters, language servers, doc generators, refactoring tools, Python bindings) can be built on the same front end as the compiler. The library is lossless (tokens plus trivia reproduce the source), error-tolerant (always a complete tree, with `Error` nodes), position-precise (node and name ranges), and generically walkable (`childrenOf` / `propertiesOf` / parent links / stable ids). It also has a JSON dump for tools in other languages. The contract is in `docs/tooling.md`. **Built since (phase 12):** `bobTooling` (`src/tooling`) answers an editor's questions about open documents, over `bobSyntax` and `bobSemantic`, and `bobc --serve` (`src/serve`) offers the same as JSON lines (`docs/serve.md`). Later phases (semantic model, compile-time `compiler` object) follow the same rules.

### 11.5 Modules and libraries **[Decided 2026-11-27: the Object Pascal unit model]**
A `module` or `lib` unit is compiled on its own, like a Pascal unit. Its compiled form carries its interface, so importers never read its source, and nobody writes a header by hand.
```
module geometry, 1.4.11
import core, 1.0;
{
    interface {                       # what importers see
        record Point { x: int32; y: int32; }
        class Shape { … }
        @[constant] ORIGIN := Point x: 0 y: 0;
        msg distance: a:Point to: b:Point -> real64 { … }
    }
    implementation {                  # invisible outside (optional: unsectioned items count too)
        record Cache { … }
    }
}
```
- **Export by section.** Unit-level declarations in an `interface { … }` block are what importers see. Everything else (in `implementation { … }`, or outside any section) is private to the module. The words differ from the `public`/`private` blocks inside classes on purpose: those control member visibility, these control what a unit exports. As in Pascal, the interface can't depend on the implementation: a public declaration whose signature or layout uses a private type is an error. This includes the private *fields* of a public class, whose types must be public because importers need the layout. Programs have no interface, so sections don't apply to them.
- **Compiled output.**
  - `bobc geometry.bob` writes `geometry.lib`, a static library.
  - `bobc -c geometry.bob` writes `geometry.obj` instead.
  - For Linux and macOS the names are the system's: `libgeometry.a` and `geometry.o`.
  - Either way it also writes `geometry.bobi`, the interface: the public declarations in bob syntax, without bodies, with every inferred type written out, plus the facts importers need:
    - constant values as literals;
    - which messages keep `self` or a parameter (escape summaries);
    - the fingerprint of every interface it was compiled against.

  `.bobi` corresponds to Delphi's `.dcu`, except that it's text, and the code is in the `.lib`.
- **Make mode.** `bobc --make app.bob` builds the modules a unit imports first, as Delphi's compiler does, but only the out-of-date ones: those whose source is newer than their `.lib`, whose recorded fingerprints no longer match, or that were built with other options or by another `bobc` (the interface's `built:` attribute, outside the fingerprint). Modules compile in parallel, each in its own `bobc` process (`-j`), starting once the interfaces they import are written; a program whose object still fits is only linked. `--unit-output-dir` puts their outputs elsewhere, and `--depfile` lets Ninja and CMake track them. Details are in `docs/building.md` "Make mode".
- **Importing.** `import geometry, 1.4;` finds `geometry.bobi` in the importing file's directory, then in each `--module-path=` directory. **[Built 2026-12-31, TG-04]** In each of those, the target's platform folders (`platform/linux/` and the like) come before the folder itself (TD3, §13). `core.io` becomes `core.io.bobi`. Imports are transitive: an interface lists its own imports. Linking a program adds the `.lib` (or `.obj`) next to each interface it imported.
- **Names.** Imported names are used unqualified (`p := Point x: 1 y: 2;`).
  - A unit's own declarations shadow imported ones, as in Pascal.
  - If two imports both declare a name, using it unqualified is an error, where Pascal let the last unit win. Write `geometry.Point` instead.
  - A module's messages are always sent to the module, `geometry distance: a to: b`, so they can't clash.
- **Fingerprints.** Each interface records a hash of itself, and the hashes of the interfaces it was compiled against. When a program imports `a` and `b`, but `a` was compiled against a different interface of `b`, compilation fails, Pascal style: "'a' was compiled against a different interface of 'b'; recompile 'a'".
  - Changing only implementation code doesn't change the fingerprint, so importers don't need recompiling.
- **Versions.** `import geometry, 1.4;` accepts 1.4.0 and later with the same major version (1.x). No version accepts any. A mismatch is an error naming both versions.
  - Versions are for people and package tools; fingerprints are what guarantee consistency.
- **No initialization sections.** Pascal units could run code at program start. bob doesn't, for the reasons constants are compile-time (§8).
- **Classes across modules** follow §5.4:
  - Concrete classes are closed to their module, so an importer can't subclass them, unless they're marked `@[open]` (phase 28). Importers can implement imported protocols.
  - `extends` on an imported class adds statically dispatched messages (§4.8). An extension in a module's interface section reaches every importer; one in its implementation section stays private.
  - Selectors are merged across modules at link time, so protocol sends work across the boundary.
- Compile-time code may use imported declarations. The JIT loads the imported libraries.

### 11.5b Compiling only what depends on a change **[Proposed 2027-01-02, CS-07]**
**The problem.** A module records the fingerprint of every interface it reaches, and is out of date when one of them changes. Imports are transitive, so in a program with a module for each class one new message compiles 616 of 1,524 modules again (benchmarks.md, "The files of real projects"). Most of them never use it.

**The aim** is to compile fewer without ever missing one (the user, 2027-01-02). So the dependencies aren't worked out afterwards from what the code looks like: they're what the analyzer had to ask to compile it at all.

**1. One gate.** A parsed interface belongs to one class, and nothing else can hold it or reach its tree. The analyzer, the code generator and compile-time code ask it questions, and asking is what records them. A use that isn't recorded can't be written.

| Question | What's recorded with it |
|---|---|
| What is `Square` in `geometry`? | the fingerprint of that declaration |
| Does `geometry` declare `Circle`? | the same, or that it doesn't |
| Who extends `array`? Which classes answer `area`? Who adopts a protocol? | the fingerprint of the whole answer |
| The module's version, kind (static or DLL) and links | the answer |

- **"No" is an answer.** Imports are transitive, so a new name in a distant module can make a name ambiguous, or a new `extends` can add a message.
- **A declaration's fingerprint covers its own text, and not what it mentions.** Whoever goes on to a type it mentions asks again, and that's recorded too. So layouts, constants and generic blocks that come through another module are covered without a rule of their own.
- **Declarations are read when asked for.** Today every module's are entered at the start, which would be asking for all of them. It should also shorten compiles with many imports: that work is why each interface in a long chain takes longer than the one before (benchmarks.md, "What made it faster").
- **A class's identity** (`"unit.Class#fingerprint"`) has the module's fingerprint today. It gets the class's own, or every class would change with its module.

**2. The rule.** `--make` asks a module's recorded questions of the interfaces as they are now. If the source, the options, the compiler and every answer are the same, so is everything the compile could have seen, and its output. If one differs, the module is compiled. This needs compiles that give the same output from the same input, which the test below checks as well.
- A module that was compiled again may have a new interface, and its importers' questions are asked of that one. So a change goes exactly as far as it's seen.
- The record is outside the interface's own fingerprint, as `built:` is.
- `sema.staleModule` uses the same record, so a library without source still fits when nothing it used has changed.

**3. The proof.**
- **A test in `tools/check.py`** makes random programs and random changes to them: bodies, messages, fields, constants, generic blocks, names that become ambiguous, imports. After each one, the incremental build must have the same bytes as a clean build. A hole in the gate shows up here.
- **The link** asks every module's questions again, so a module that's out of date is an error, whoever built it.

**To settle first:**
- the list of questions: every place that looks at all modules today, such as `declarationsNamed`, reflection's tables and the compile-time evaluator
- where the record is kept: in the `.bobi`'s header, or in a file beside it
- how fine a declaration is: a whole class, or its messages and its layout apart. Apart, a new message leaves those alone that only hold the class
- what the editor's server and the tools, which share the analyzer, do with the record

### 11.5a Namespaces **[Decided 2026-11-30, the user's call: blocks, qualified by default, opened with `use`]**
A unit can divide its declarations into named namespaces. Outside a namespace its names are written qualified, unless a `use` line opens them, as in C++ (`using namespace`, `using std::string`, `namespace fs = …`) and Python (`from x import a, b`, `import x as y`).
```
module io, 1.0.0
{
    interface {
        namespace net {
            class Socket { … }
            namespace http {
                class Request { … }
            }
        }
    }
}

program app, 1.0.0
import io, 1.0;
use io.net;                         # open all of net:        Socket
use io.net.http { Request };        # open only these names:  Request
use rpc := io.net.rpc;              # an alias:               rpc.Call
{ … }
```
- **Inside its unit.** A namespace belongs to the unit that declares it: `namespace net` in module `io` is `io.net`. Units never add to each other's namespaces, so there's no question of who owns one.
- **Blocks.** `namespace a { … }` and `namespace a.b { … }` at unit level, in an `interface` or `implementation` section, or inside another namespace. The same namespace may be opened several times in a unit (for example in both sections). A section can't be inside a namespace.
- **What goes in one:** classes, records, enums, `type` declarations, constants, `extends` of a type, `@[compiletime]` blocks and nested namespaces. The program's and module's own messages (`msg` at unit level, D6) and `extends Platform` stay at unit level: a namespace isn't a value you send to.
- **Qualified by default.** Code inside a namespace sees its own names, then those of the namespaces around it, then the unit's top level, inner names shadowing outer ones. Anything else is written qualified: `net.Socket` (relative to where the code is, so `http.Request` inside `net` works), `io.net.Socket` through the module, `kernel.mm.Page` through a dotted module name. An imported module's top-level names stay unqualified as before, so existing code is unchanged.
- **`use` lines** follow the imports in the unit header, and apply to the whole unit:
  - `use io.net;` opens every name of the namespace;
  - `use io.net.http { Request, Response };` opens just those names;
  - `use rpc := io.net.rpc;` makes `rpc` stand for the namespace.

  A path starts with an imported module's name (the longest that matches, for dotted module names) or one of the unit's own namespaces. `use` is a contextual word, like `import`.
- **Clashes.** After the code's own namespaces and the unit's top level, names chosen by `use … { … }` come first, then names opened by `use x;` together with imported modules' top-level names. Two different declarations at the same step are `sema.ambiguousName`, which shows the qualified spellings. So naming the one you want in a `use … { … }` list settles a clash.
- **Names are distinct per namespace.** The same name can be declared in two namespaces of one unit. Symbols, reflection's `qualifiedName` and `Class named:` use the full path: `class.io.net.Socket`, `"io.net.Socket"`.
- **Interfaces** write each exported declaration inside its namespace block, and every reference fully qualified (`io.net.Socket`).
- **The rule, stated once (decided 2026-12-12, D8.3, the user's call; built 2026-12-12, P19-06: the hints on `sema.unknownNamespace` and `sema.importNotFound`):** `import` brings a module into the program; `use` only shortens names. `use` never loads anything, and `import` never opens a namespace. The rule goes at the top of the book's modules chapter and next to both productions in grammar.md. Two diagnostics point the other way: `use x;` where no import provides `x` adds "did you mean `import x`?", and `import x;` where `x` is one of the unit's own namespaces adds "namespaces are opened with `use`". Not chosen: renaming `use` to `open` (OCaml, F#), which would give "open" two unrelated meanings next to `@[open]` (D15) and collide with `File open:`.
- **Rejected:** opening a namespace for one message or block (C++'s block-scoped `using`): lookup that changes from message to message makes it hard to tell where a name comes from, and it can be added later without breaking anything. Reusing `import` to open a namespace: one statement would both load a module and change lookup, and `import kernel.mm` would be ambiguous between a dotted module and a namespace. Open by default (option (b)), which is how imports work: the user preferred C++'s explicit opening.

### 11.6 Repository layout
As of 2027-01-01 (build instructions: `docs/building.md`):
```
CMakeLists.txt, CMakePresets.json, cmake/   the build, and scripts for the LLVM check, the compiler and front end ids,
                     and embedding the core
src/shared/          abi.h, objectModel.h: names, ids and layouts the compiler and runtime share; target.h,
                     targetFeatures.h: the systems bobc builds for; bobDebug.py: the display script for gdb and lldb
src/core/            scalar.bob, containers.bob: the scalar types' messages and the arrays' sort in bob, compiled into the front end
src/syntax/          bobSyntax (no LLVM): source, diagnostics, lexer, ast, parser, lint
src/semantic/        bobSemantic (no LLVM): types, semantic model, analyzer, interface files, query API
src/tooling/         bobTooling (no LLVM): open documents and what an editor asks about them
src/serve/           bobServe: `bobc --serve`, JSON lines over bobTooling
src/compiler/        bobCompiler: codegen/ (semantic model → LLVM IR), compiletime/ (ORC JIT), driver/ (options, make mode,
                     object emission, linking, Natvis, `--check-targets`)
src/import/          bobImport: C headers (libclang) and Windows metadata → bob modules
src/runtime/         bobrt in its several builds (§10.2)
src/python/          the `bob` Python module
src/tools/           bobc and bobimport, thin mains
tests/               bobTests and bobToolingTests; programs/ (bob programs they compile and run, with runLinux/ and
                     runMacos/ for the versions those systems need), fuzz/, runtimeFuzz/, python/, threadSanitizer.sh
bench/               bob vs C++ benchmarks and bobBench
examples/            Win32 and Direct2D programs
tools/               check.py (the local checks), unicodegen/ (generates the Unicode tables), bench/ (compile-time and
                     IR measurements), python/ (example scripts), hooks/, serveFuzz.py
3rdparty/            pybind11, winmd; Python and the Win32 metadata go here, untracked
```
Still planned: more of the core in bob, and a standard library in modules (`bob-proposal-compiletime-core.md`, `bob-proposal-streams.md`).

Runtime unit tests: gtest needs the CRT, so `bobTests` compiles the runtime sources in a *hosted* configuration (same sources, a different platform shim). End-to-end tests cover the real freestanding build. The Linux and macOS runtimes have tests of their own beside their builds (`src/runtime/linux/tests`, `src/runtime/macos/tests`).

---

### 11.7 Hosted Linux x86-64 **[Decided 2026-12-28, building: `bob-proposal-linux-port.md`, roadmap "Linux port (LX)"]**
The plan is `bob-proposal-linux-port.md`. **State on 2027-01-01** (roadmap, "Linux port (LX)"): steps 0 to 3 are built (LX-01 to LX-11: the runtime over libc, `--target=linux`, files, threads), and so are C signatures (LX-12 to LX-14: records by value, and a generated test against GCC and clang) and `-g` with DWARF for gdb and lldb (LX-18 to LX-20). `@[links:]` is built too (LX-23). Not built: `bobc` running on Linux (LX-15 to LX-17), and bob libraries as `.so` with `Library load:` (LX-21, LX-22). Its decisions, as the user took them:
- **LD1 [Decided 2026-12-28, user]:** hosted Linux programs link libc, but only as the way into the OS. bob keeps its own allocator, strings, containers, number formatting and `memcpy`. Freestanding and UEFI stay libc-free and unchanged.
- **LD2 [Decided 2026-12-28, user]:** the oldest supported glibc is 2.34 (Ubuntu 22.04, Debian 12, RHEL 9). From that version threads and `dlopen` are in `libc.so.6`, so one generated stub is enough. `tools/check.py` runs the runtime's tests in a glibc 2.34 container (AlmaLinux 9), where there's Docker, so nothing newer creeps in.
- **LD3 [Decided 2026-12-28, user; revised the same day]:** one program supports both systems with a module per system, with the same name and interface, in `platform/windows/` and `platform/linux/`. For a few lines, an ordinary `if` or `case` on a new built-in name, `Target`. No `#if`. Designed in `bob-proposal-target-and-build-options.md`; `Target`, the `platform/` folder search and build options are built on main (TG-01 to TG-05) and merged into the Linux port, not built on its branch. **Built 2026-12-31:** `Target` (TG-01), conditions decided when compiling (TG-02), the folder search (TG-04, with `platform/macos/` and the families `apple` and `unix`, TD3 in §13) and `--check-targets=` (TG-07). Not built: TG-03 and build options (TG-05).
- **LD4 [Decided 2026-12-28, user; revised the same day]:** Windows-only features on Linux.
  - A Windows-only feature, such as `ThreadOptions apartment:`, is a compile error on Linux (`sema.notOnTarget`, naming the systems that have it). It's an error only in code the target keeps (TG-02, built: `semantics.md` "Conditions decided when compiling"). Every "not available on this target" error, today's `sema.platformHosted` cases included, goes through one function, so that rule is added in one place (TG-02). Built for Linux and macOS with TG-06; `apartment:` is the only such feature.
  - `nativeHandle` answers the thread's `pthread_t`. To keep it valid as long as a Windows `HANDLE` would be, the runtime keeps each `startOnNewThread` thread joinable and joins it only when the task's last reference and every `NativeThread` from `duplicateNativeHandle` have gone. A `NativeThread` holds the same `pthread_t`; closing it does nothing else. **Built 2026-12-29 (LX-08)**, with `pthread_detach` in place of a join: it frees an ended thread just the same, and never waits for a running one.
  - Priorities: `idle` is `SCHED_IDLE`, `low` nice +10, `normal` unchanged, `high` nice −10, `realtime` `SCHED_FIFO`. A priority the system refuses (usually `high` and `realtime` without `CAP_SYS_NICE` or a raised `RLIMIT_NICE`) traps, as other bad options do (D13).
- **LD5 [Decided 2026-12-28, user]:** compile-time code from imported modules when cross-compiling. Compile-time code runs on the machine `bobc` runs on, and a module built for the other system can't be loaded into its JIT. Importing such a module is allowed; it's an error, `compiletime.otherTarget`, only when compile-time evaluation reaches code from it, reported at the constant, expression or block that needed it (as an imported bob DLL's code already stands in as stubs). `sema.otherTarget` stays the error for importing a module built for the wrong system for the program itself. Later, not in steps 0–4: `--make` also builds such a module for the host and the JIT loads that copy (roadmap §4).
- **LD6 [Decided 2027-01-01, user]:** `@[links: "x"]` is found by one rule for every target, whatever machine `bobc` runs on. It looks in:
  1. the source's folder, or the imported module's own
  2. the `--module-path=` folders
  3. `--sdk-lib-path=`
  4. the target system's own libraries, if this machine has them

  Only the file's name belongs to the system: `x.lib` on Windows; `libx.tbd`, `.dylib` or `.a` on macOS; `libx.so` or `.a` on Linux. So nothing is special about building for Linux from Windows: that machine just has no Linux libraries of its own. All three work this way (Linux since LX-23, 2027-01-01). `.def` files, which only Windows has today, are to work for all three (TG-08).

### 11.8 Hosted macOS arm64 **[Decided 2026-12-30, built: `bob-proposal-macos-port.md`, roadmap "macOS port (MX)"]**
The plan is `bob-proposal-macos-port.md`. All its steps are built (MX-01 to MX-11, 2026-12-30, on main since 2026-12-31): the runtime over `libSystem`, `bobc` running on a Mac, `--target=macos`, compile-time code, C calls by Apple's arm64 rules (§6.6), `-g` with DWARF in a `.dSYM` and a display script for lldb, and bob libraries as `.dylib` with `Library load:`. Its decisions, as the user took them:
- **MD1 [Decided 2026-12-30, user]:** arm64 only. No Intel Macs.
- **MD2 [Decided 2026-12-30, user]:** the oldest supported macOS is 14.4, the first with a public call for sleeping on a word (`os_sync_wait_on_address`, §10.4 decision 8).
- **MD3 [Decided 2026-12-30, user]:** programs are linked by `ld64.lld` against bob's own `libSystem.tbd`, so no Xcode is needed. The linker also signs them (ad hoc), which arm64 requires.
- **MD4 [Decided 2026-12-30, user]:** `bobc` is built against Homebrew's `llvm` and `lld`, 23.1, for now.
- **MD5 [Decided 2026-12-30, user]:** `ThreadOptions processors:` works when it names all the processors, and traps (`threadNotStarted`) when it names some, as LD4 does with a priority the system refuses. Apple's arm64 can't keep a thread on chosen processors.
- **MD6 [Decided 2026-12-30, user]:** priorities: `idle`, `low` and `high` are the quality-of-service classes background, utility and user-interactive, and `realtime` is `SCHED_FIFO` at its highest. None needs special rights.

What follows from the processor and from decisions taken elsewhere:
- What only x86-64 has is `sema.notOnTarget` (§6.7), and so is `ThreadOptions apartment:`, as on Linux (LD4).
- `macos` and `arm64` are members of `TargetOs` and `TargetArchitecture`, and `Target isApple` is there (TD2, §13).
- `@[links:]` follows LD6's rule. Only a program looks for its libraries; a module records their names.
- `Library load:` with a bare name follows the same rule as on Windows (P33-07, done here 2027-01-01): beside the program, then in the system's folders. bob looks itself, and gives `dlopen` the full path.

## 12. Phased plan

| Phase | Deliverable | Exit criterion |
|---|---|---|
| 0 ✅ | CMake skeleton, LLVM found, gtest `bobTests`, `bobc` stub; `bobrt` freestanding with `bobStart`, console write, exit; link with lld-link | A hand-written LLVM IR "hello" links against bobrt with no CRT and runs. **Done 2026-11-27:** 16/16 tests pass in Debug and Release; exes import only kernel32 |
| 1 ✅ | Lexer + parser for §3 (all constructs), AST, `--dump-ast` | Parses all of scratch-lang's tests (converted) and the §3.8 example. **Done 2026-11-27:** `bobSyntax` library (lossless, error-tolerant, tool-reusable); 17 converted scratch tests + §3.8 example + a file of every §3–4 construct parse cleanly; 67/67 tests in Debug and Release |
| 2 ✅ | Sema + codegen for primitives, locals, records, intrinsic sends, `main:`, `return` | `factorial`/`fib` programs compile, run and return correct exit codes. **Done 2026-11-27:** `bobSemantic` (no LLVM) + LLVM codegen; also pulled in from phase 3: `if`/`while`/`for … to:`/`loop`/`break`/`continue`/integer `case`. Overflow modes, checked conversions and runtime traps (exit 101). 11 run programs at -O0 and -O2; 119/119 tests in Debug and Release. Rules as built: `docs/semantics.md` |
| 3 ✅ | Blocks: block values, non-escaping closures, inlined `do:`/`to:do:`/`ifTrue:ifFalse:`; `for` over collections once they exist; `--explain-dispatch`. (Control statements were done in phase 2.) | Block/closure programs; dispatch report shows tier 0/1. **Done 2026-11-27:** block values and types, bare-`block` inference from message bodies, capture by reference, inlined `ifTrue:`/`ifFalse:`/`ifTrue:ifFalse:` (value-producing)/`to:do:`/`timesRepeat:`, `--explain-dispatch`; 134/134 tests in Debug and Release. `do:` and `for` over collections wait for phase 5 collections |
| 4 ✅ | Classes: layout, `new`, ARC insertion, static dispatch + CHA, class objects, selectors, `bob_msgSend` + cache, protocols | Polymorphism tests; leak report shows 0 bytes at exit. **Done 2026-11-27:** classes (fields, initializers, accessors, `self`/`super`, static messages, `extends`), protocols (required/default, refinement, conformance checks), dispatch tiers 1/1v/2 chosen by closed-hierarchy analysis, MASM `bob_msgSend` with per-class cache, ARC with leak report at exit, minimal class optionals (`C?`, `nil`, `ifNotNil:`). 146/146 tests in Debug and Release; every run program leak-free at -O0 and -O2 |
| 5 ✅ | Built-ins: `string` (UTF-8, views, conversions), `array`, `dictionary`, `hashtable`, `set` with element-type inference and inferred unions, COW | String/collection test suite incl. grapheme cases. **Done 2026-11-27:** enums (ordinal messages, `fromValue:`, enum sets as bitmasks, exhaustive `case`), subranges (checked in, free out), distinct and `@[alias]` named types, optionals of every value type; immutable ARC strings with byte/codepoint/grapheme views (UAX #29 tables from Unicode 16.0 via `tools/unicodegen`, all of `GraphemeBreakTest.txt` passes), conversions and `printString`; COW `array`, `dictionary`, `hashtable`, `set`, fixed arrays indexed by enums or subranges; element types inferred from literals and first stores; mixed literals give a shared class/protocol or a closed union (`case`, `ifKindOf:do:`, `printString`; unions removed again on 2026-11-27, §4.5); `main:` gets real `args`. 166/166 tests (Release; no Debug LLVM on the build machine); run programs leak-free at -O0 and -O2. Rules as built: `docs/semantics.md`. Not done yet: per-call-site specialisation of `nums:array` parameters (an annotation is required), opaque string indices and slicing, normalisation/case mapping, `select:`/`collect:`, shortest round-trip real printing |
| 6 ✅ | Compile-time execution via ORC; `compiler` object; `meta`; static asserts; constant tables. Revisit type-returning compile-time messages under the §4.5 leash rules | Compile-time CRC table and layout asserts work; decision made on `RingBuffer of: T`. **Done 2026-11-27:** unit-level constants (always compile-time, dependency-ordered, embedded as read-only data), `@[compiletime]` messages, expressions and blocks, the `compiler` object (`error:`/`warning:`/`note:` at the sending line), `meta` (size, alignment, typeName, name, type, count, members, elementType, fields), compile-time code JIT compiled with ORC against the hosted runtime (`bobrtHosted`), traps and endless loops reported as compile errors, layout rules shared by `meta` and checked against LLVM. A CRC-32 table generated at compile time checks `"123456789"`, and record layout asserts fail compilation at the asserting line. `RingBuffer of: T`: leash rules confirmed, built as a separate step after this phase. Not yet: compile-time unrolling and splicing over `meta fields`, `compiler target`/`readFile:`, synthesising messages and classes |
| 7 ✅ | Modules/libraries: interface files, imports, separate compilation, versioning | Multi-module program with a static lib. **Done 2026-11-27:** the Object Pascal unit model (§11.5): `interface { }` / `implementation { }` sections, `bobc` builds a module or lib into a `.lib` (or `-c` `.obj`) plus a generated `.bobi` interface (bob syntax, no bodies, types and constants written out, escape summaries), imports found next to the source or on `--module-path=`, transitive, with semver checks and Pascal-style interface fingerprints (`recompile X`), unqualified names with module qualification on a clash, cross-module direct, vtable and protocol dispatch, stack placement and compile-time code through imported code. A program built from a module and a static lib passes; implementation-only changes keep the fingerprint. Not yet: `extends` on imported classes, dictionary constants in interfaces, dynamic libraries |
| 8 ✅ | Reflection levels + Reflector capability; escaping closures; `weak`/`unowned`; a runtime query for whether an object is on the stack or the heap (a separate header flag bit, since string literals are immortal too) | Reflection tests per level, including denied access. **Done 2026-11-27, part 1:** escaping closures (inferred escape, stack environments vs ARC heap closures, shared boxes for mutable captures, block fields/results/optionals; block types later rewritten as `block { T -> R }`), `@[weak]`/`@[unowned]` fields and variables (zeroing weak, trapping unowned, weak counts in the header), the header's stack flag and `bobObjectIsOnStack`, all across modules; 195/195 tests in Debug and Release. **Part 2:** itable dispatch for protocol sends (`docs/proposals.md` §2, Stage 1): read-only witness tables per class and protocol, protocol messages may return records, `bob_msgSend` kept for reflection only, reaching messages through selector-dropping thunks (§2 Stage 2: instance messages take `(self, args…)`); as fast as a vtable send with one receiver, a tie with `bob_msgSend` when polymorphic; 200/200 tests. **Part 3 (8a):** reflection levels (`none`, `identity`, `introspect` default, `invoke`) per class, per unit and capped by `--reflect-max`; `Class` values (`obj class`, `Button class`, `name`, `superclass`, `isKindOf:`, `respondsTo:`, `=`); `obj isOnStack`; method-table thunks only at `invoke`; 204/204 tests. **Part 4 (8b):** per-class introspection tables (`BobClassMeta`) from `introspect`; `c fields` (the same `FieldMeta` as `T meta fields`, which now also works outside compile-time code), `c messages` (`MessageMeta` with signatures), `c protocols`, `c get:of:` typed by context and checked at compile time or at runtime (trap `reflection mismatch`); 207/207 tests. **Part 5 (8c):** `perform:on:with:…` (signature-checked, dispatched from the object's own class through the `.msgSend` thunks), `set:of:to:`, `c new`, `Class named:` (qualified or unique bare names; a program-wide registry built by the linker from the `.bobcls$m` COFF section), `c qualifiedName`, the `Reflector` on `main` (`sema.reflectorRequired`; modules record `reflector: "needed"` in their interface); 216/216 tests. **Part 6:** containers of blocks (array elements, dictionary/hashtable values; parameter types from the element type; one element type per block shape; not keys, set elements or fixed-array elements); 220/220 tests. Phase 8's planned work is complete |
| 9 ✅ | Systems profile: `unsafe`, pointers, volatile, packed/align, inline asm, freestanding target | Boots a UEFI "hello" or a minimal kernel under QEMU. **Part 1 (9a), 2026-11-27:** pointers per §6.5: non-null `pointer to: T`, `volatilePointer to: T`, optional `[pointer to: T]?`, bounds-checked `slice of: T`, `@[unsafe]` regions, `address`/`contents`/`p.x`/`advancedBy:`/`asPointer`/`slice:`, checked conversions (trap `invalid pointer`), frame-bound pointers checked by the escape analysis (`sema.pointerEscapes`); 229/229 tests. **Part 2 (9b):** `@[align: n]` (powers of two up to 4096) on records, record fields and variables; C layout, checked against LLVM; more than 16 bytes rejected where storage is heap (`sema.alignTooLarge`); not combined with `@[packed]` yet; 233/233 tests. **Bracketed block parameters** `{ [a, b] … }` replace `{ :a :b | … }` (§3.5); 235 tests. **Part 3 (9c):** `@[extern: "C"]` imports (bodiless messages, calls need `unsafe`) and exports, `@[symbol:]`, C types only, `cFunction { T -> R }` from capture-free block literals, Windows x64 C ABI for records (§6.6); 239/239 tests. **Part 4 (9d):** no free-form inline asm (§6.7): `port of: uint8|uint16|uint32` (one `in`/`out` per access), `Cpu` messages for single instructions (`cli`/`sti`/`hlt`/`pause`, `rdtsc`, control registers, MSRs, `invlpg`, `lgdt`/`lidt`, `cpuid`) as fixed inline asm with memory clobbers, and `.obj`/`.lib` inputs to bobc for assembly files (modules pack their `.obj`s); 247/247 tests. **Part 5 (9e), 2026-11-28:** `@[interrupt]` / `@[interrupt: n]` handlers behind a compiler-generated naked entry stub (Windows x64 volatile registers and `xmm0`–`xmm5` saved, `cld`, `iretq`), vector-checked error codes, built-in `InterruptFrame`, `interruptEntry:` for the IDT address, and an inferred no-allocation/no-ARC check through static calls (§6.8). The stubs are tested by entering them in user mode with a fake frame (same-privilege `iretq`); 251/251 tests. **Part 6 (9f), 2026-11-28:** `--profile=freestanding|uefi` with `extends Platform` hooks (§6.4): `bobrtFreestanding` (the same core plus a size-class allocator over the program's pages), `--entry=`, and EFI applications with no imports. **A UEFI hello boots under QEMU**: it allocates, writes to COM1 and halts through the hooks. The runtime's OS layer is behind `platform/platform.h` and its atomics behind `core/atomics.h` (`docs/porting.md`); 255/255 tests. **Done 2026-11-28** (tracker P9-01..24): the phase also took in the bracketed block parameters, benchmarks, Console/File/Clock (§10.3), concurrency stages 1–6 with pools (§10.4), extensions (§4.8), private messages, interrupt handlers bound to objects with `@[spinLock]`/`@[deferred]` (§6.8 decision 8), and a bob UEFI boot loader that starts a bob kernel |
| 10 ✅ | Python bindings over the semantic model | Script enumerates classes/sends in a module. **Done 2026-11-28:** `import bob` (pybind11 3.1.0 from `3rdparty/pybind11`, against the bundled python-build-standalone 3.13 in `3rdparty/python`, as in curvy; the user chose pybind11). It parses and analyzes only (no LLVM, no compile-time code), with read-only views of a unit's classes, fields, messages, records, enums, types, send sites (kind, target, `--explain-dispatch` text) and diagnostics. It's a thin layer over the C++ query API `src/semantic/query.h` (§11.4). `tools/python/listUnit.py` enumerates a unit; `docs/python.md`; 309/309 tests |
| 11 ✅ | Error handling, contracts, runtime performance | Error handling, pre/post, protocol contracts, error-return traces, the object heap rewrite. **Done 2026-12-09** (tracker P11-01..20): general failures (`fail`, `ifFailed:`, `error { }` sections, §5.6 items 3–4), failing `@[async]` messages, `ContractFailure` across modules, 16-byte strings with 15 bytes inline (P11-14), the object heap rewrite (P11-11..13: finer size classes, per-thread heaps, memory given back), fixed-array element paths and large aggregates, a thread start race fixed, static-module classes matched across images; 434/434 tests |
| 12 ✅ | C header import and native binaries (§6.9): `bobimport` (libclang), opaque handles, strings into C, unions, generated import libraries, `--subsystem=windows`, `bobc --dll` with C exports; later bob-to-bob DLLs over `bobrt.dll` | A Win32 GUI program (window, message loop, GDI text) built from a generated `win32` module; a bob DLL called from C. **Done 2026-12-03** (tracker P12-01..27): all of the above, bob-to-bob DLLs over `bobrt.dll`, COM (Direct2D, DirectWrite) from Microsoft's Win32 metadata, loadable kernel modules in a bob kernel, SIMD vector types and `--cpu`, namespaces, and the syntax-review items (`-> T` results, flow narrowing, `check that:`, interpolation, untyped constants, one attribute spelling, `return` in non-inlined blocks); the Book of Bob (`docs/bob.md`) started |
| 13 ✅ | Enums with payloads (tagged unions), `proposals.md` §3, decided 2026-12-09: no `union` keyword; payloads of any local type with ARC glue; `case` binds `{ [n] … }`; `is:` and per-member optional queries; recursion by value refused; first member with a zero payload as the default; `=` and `printString` when every payload allows it | A driver request queue and a state machine with object payloads, exhaustive, leak-free at -O0 and -O2, across a module boundary. **Done 2026-12-10** (tracker P13-01..07): also `=`, printing, hashing, keys and compile-time constants of payload enums; the Book of Bob revised; 448/448 tests. Not yet: payload enums as error types (phase 20) |
| 14 ✅ | Review fixes (`docs/roadmap.md`): examples and boot programs fail fast, cleanup-on-failure tests, test constants, conflicting protocol defaults, unknown attributes | **Done 2026-12-10** (tracker P14-01..08): found and fixed right-to-left evaluation of binary operands; 456/456 tests |
| 15 ✅ | Setters (`proposals-classes.md` 2.6): `p count := v`, `msg count := n:T`, computed properties, protocol setters satisfied by public fields, pointer and port `contents :=` | **Done 2026-12-11** (tracker P15-01..04): `sema.setterSyntax` with a fix-it, `bobc --fix`, the repository migrated with it; 461/461 tests |
| 16 ✅ | `@[noalloc]` (`proposals.md` §1): a proven promise that a message never allocates or touches a reference count; class and unit defaults; protocol and override contracts; interrupt handlers and Platform hooks are noalloc; pass-through block parameters and `@[noalloc]` block types (D2) | A fixed-array ring, a driver callback and a pass-through iterator, clean at -O0 and -O2, across modules. **Done 2026-12-11** (tracker P16-01..05): clean messages compile with no retain or release (borrow mode), `bobc --explain-effects`; 466/466 tests |
| 17 ✅ | Tuples and multiple results (§3.6 D1): `tuple [count: int32, name: string]` and `tuple [int32, string]` as types and literals, the context rule for unnamed literals, `.name` access, destructuring `[x, y] := v` and `for [k, v] in …`, named converts to unnamed | Several results from one message, swapping, tuples in containers, as keys and across a bob DLL, leak-free at -O0 and -O2. **Done 2026-12-11** (tracker P17-01..05): tuples are interned anonymous records; `=`, printing, hashing, compile-time constants, reflection `perform:`; C signatures refuse them; 471/471 tests |
| 18 ✅ | Scoped cleanup: `msg destroy` (proposals-classes §1.5), scope-exit release (§6.1) and `defer { }` / `defer ifFailed { [e] }` (§5.6 item 4.6, D3) | Destroy order through three levels, stack objects destroyed on every exit, defers on every exit kind, across a static module and a bob DLL, leak-free at -O0 and -O2. **Done 2026-12-11** (tracker P18-01..06): every local is released and every stack object destroyed when its scope ends; `bobRetain`/`bobRelease` ignore destroyed objects; no generated `copy` with a `destroy`; COM-shaped test rewritten with `defer` |
| 19 ✅ | Syntax revisions: every block is a function, `unsafe` keyword, unit-level `msg`, parenthesised parameters, `if` and `case` as expressions, `async` mark, `run`/`run:`, `for … in` over own classes | **Done 2026-12-21** (`docs/roadmap.md`, phase 19; tracker P19) |
| 20 ✅ | Errors: payload enums as error types, several error types in one section, `@[fails: E]` on any message, bare `fail;` | **Done 2026-12-21** (`docs/roadmap.md`, phase 20; tracker P20) |
| 21 ✅ | bobimport ownership: COM classes and handles that release themselves, factory wrappers, agile references, `utf16Into:` | **Done 2026-12-24** (`docs/roadmap.md`, phase 21; tracker P21) |
| 22 ✅ | Freestanding showcase rewritten: shared boot modules, checked PE loader, `LoadError` | **Done 2026-12-25** (`docs/roadmap.md`, phase 22; tracker P22) |
| 23 ✅ | `@[mutating]` messages, write-back through accessors, `incr`/`decr` | **Done 2026-12-26** (`docs/roadmap.md`, phase 23; tracker P23) |
| 24 ✅ | Class-side inheritance, `-> Self`, mandatory `@[override]`, overridable accessors, class values | **Done 2026-12-26** (`docs/roadmap.md`, phase 24; tracker P24) |
| 25 ✅ | `supports:` with narrowing, `case` over classes, narrowing in `defer` | **Done 2026-12-27** (`docs/roadmap.md`, phase 25; tracker P25) |
| 26 ✅ | Threads, part 1: `Thread current`, thread options, native handles, `@[threadLocal]` | **Done 2026-12-27** (`docs/roadmap.md`, phase 26; tracker P26) |
| 27 ✅ | Privacy rules, `readable { }` fields, abstract messages; `@[final]` dropped | **Done 2026-12-27** (`docs/roadmap.md`, phase 27; tracker P27) |
| 28 ✅ | `@[open]`: subclassing across modules, new versions of a bob DLL, `--compare-interface` | **Done 2026-12-27** (`docs/roadmap.md`, phase 28; tracker P28) |
| 29 ✅ | The core: the scalar types' messages declared in bob (`src/core/scalar.bob`) | **Done 2026-12-27** (`docs/roadmap.md`, phase 29; tracker P29) |
| 30 ✅ | Threads, part 2: executors, `@[runsOn:]`, threads that C started. `@[threadLocal]` in freestanding programs is postponed | **Done 2026-12-27** (`docs/roadmap.md`, phase 30; tracker P30) |
| Generics ✅ | `generic [T: type] { … }` blocks: classes, records, enums and extensions, `requires`, value blanks (§4.5), outside the phases | **Done 2026-12-28** (`bob-proposal-generics.md`; tracker GN) |
| 31 ✅ | Solid ground: local checks (`tools/check.py`), sanitizers for the front end, a hash check on the metadata download, the licence (MIT) | **Done 2026-12-29** (`docs/roadmap.md`, phase 31; tracker P31) |
| 32 ✅ | Finish what's decided: a generic class constructed in an expression, `(Box of: string) v: "x"` (§4.5) | **Done 2026-12-29** (`docs/roadmap.md`, phase 32; tracker P32) |
| 33 ✅ | Cheap fixes: `sema.unusedLocal` and `_ := …`, `--warnings-as-errors`, `sema.alwaysTraps`, counts that stop at a limit, a seed for table hashes, where `Library load:` looks, number checks in `bobc --serve`, `sema.blockHoldsSelf` (§13) | **Done 2026-12-31** (`docs/roadmap.md`, phase 33; tracker P33) |

Phases 34 to 49 are planned in `docs/roadmap.md`; of phase 34, P34-07 is built (§13, "Stack overflow"). Beside the phases run tracks with ids of their own:

| Track | What | State on 2027-01-01 |
|---|---|---|
| LX | Hosted Linux x86-64 (§11.7) | Steps 0 to 4 and 6 are built (LX-01 to LX-14, LX-18 to LX-20, LX-23); the rest isn't |
| MX | Hosted macOS arm64 (§11.8) | **Done 2026-12-30**, MX-01 to MX-11 |
| TG | `Target`, platform folders and build options (§13) | TG-01, TG-02, TG-04, TG-06 and TG-07 are built (2026-12-31); TG-03, TG-05 and TG-08 aren't |
| DBG | Debugging (`bob-proposal-debugging.md`) | Step 1 is built (`bobc -g`, Natvis), and DWARF for Linux and macOS; DBG-2 to DBG-8 aren't |
| CS | Compiler speed | CS-01 to CS-03 are built; CS-07 is proposed (§11.5b) and next; CS-04 to CS-06 aren't |

---

## 13. Open questions (summary)
The paragraphs below were written phase by phase, and some of it has changed since. The current state: a program's messages need no `@[static]` (D6); results are written with `->`; a setter is `p x := v`; records still can't hold references, but protocol messages can return records; classes are closed unless `@[open]` (D15); generics are built. The decisions of the ports are in §11.7 (Linux, LD1 to LD6) and §11.8 (macOS, MD1 to MD6).

Decided 2026-11-29: results are written `-> T` after the selector, for messages, block types and `cFunction` types, replacing `[T]`; brackets after the arrow only group or form a tuple; `^T` rejected; old spelling is `parse.oldResultType` (§3.6, built the same day).

Decided: `x := 4;` implicit declaration with inference (§3.3); block parameters are bracketed, `{ [a, b] … }`, and `|` is gone from the language (§3.5); phase 4 choices (confirm or change): object creation without `new` (§4.3a: `p: Point;`, constructor messages from public fields, required fields must be passed, automatic per-class `init`, `copy`, stack placement by escape analysis and checked `@[stack]`, records stay values), outside code reaches public fields through synthesized accessors `p x`/`p x: v`, `=`/`<>` on references compare identity, records can't hold references, every instance message gets a vtable slot, protocol messages can't return records yet (docs/semantics.md); `<>` for not equal and `shl`/`shr` word operators, no `<< >> == ~= ??` (§3.2); parameters and `for` variables are read-only, `and`/`or` short-circuit, runtime traps exit with code 101, program messages must be `@[static]` (docs/semantics.md); no `@` on keyword parts (§3.4); conventional operator precedence (§3.4); no symbol literals (§9); `@[protocol] class` replaces a `protocol` keyword (§4.4); concrete classes are closed to their module and there's no `@[open]` (§4.3, §5.4); unary binds tightest, no `->` (§3.4); no cascades (§3.4); compact message declarations with optional rename (§3.6); records allow both layout-prefix inheritance and embedding (§4.2); overflow traps by default, `@[overflow:]` at any level (§4.1); byte-wise string equality (§7.2); reflection access by capabilities, header declarations later (§9); generated import libs with SDK fallback (§11.2); inferred container element types, mixed contents only through a shared class or protocol (inferred unions removed 2026-11-27), `array of: T` annotation (§4.5); compile-time reflection via `meta` (§8.3); records can't implement protocols (§4.4); `generic` blocks for classes and extensions, compile time only (§4.5; until 2026-12-26 the plan was type-returning compile-time messages); enums `enum Name : type { a := 1; }`, no implicit integer conversion, Pascal ordinal features, `set of: Enum` bitsets instead of flags, enum-indexed arrays, `case x of { … } else { … }` statement with Pascal labels (§4.6); formal control statements `if/else if/else`, `while`, `for … in`, `loop`, `break`, `continue`, braces always required, `whileTrue:`/`caseOf:` removed (§3.5); Pascal subranges, `type Name := ...`, `[ ]`-only grouping in type positions; named types are distinct by default, with `@[alias]` (§4.7).

Phase 33 decisions **[Decided]** (user, 2026-12-30):
- **Variables nobody reads** (`sema.unusedLocal`, P33-01) are a warning, not an error. Reported when nothing reads the variable at all, not for a last value that nobody reads. Left out: loop variables, parameters, block parameters, and variables whose value does something when it's let go. `_ := e;` lets a value go on purpose, and `_` is no longer a variable. `bobc --warnings-as-errors` (P33-10) makes every warning an error. There's no way to silence one warning.
- **Constant expressions that must trap** (`sema.alwaysTraps`, P33-02) are an error, like a literal that doesn't fit. Named constants count, but code that a constant condition rules out isn't looked at, so `if SHARDS > 0 { n / SHARDS }` compiles when `SHARDS` is 0. Value blanks of generics never count.
- **Table hashes get a seed for each process** (P33-04), so the order of iteration may differ from run to run: tables have no fixed order. `BOB_HASH_SEED=n` repeats a run exactly. Freestanding programs keep a fixed seed.
- **"Kept by `self`"** (P33-09), for the warning about a block that holds `self` or one of its fields: the block is (a) stored in a field of `self`, (b) added to a container in a field of `self`, or (c) passed to an object in a strong field of `self`, to a message that stores it in that object. Case (c) needs a summary of what a message keeps in its receiver, in module interfaces too. As built, (c) goes further down: an object held by such an object, or in a container of `self`, counts too, since that's the same cycle. No warning for tasks and pools, for `@[weak]` and `@[unowned]` fields, or when the code that will run can't be seen. Built 2026-12-31 as `sema.blockHoldsSelf`.
- **Built in phase 33 without a decision of their own:** counts that stop at a limit (P33-03, P33-11, §6.1); `Library load:` with a bare name looks only beside the program and in the system's directories, on Windows and macOS (P33-07); `bobc --serve` checks `line`, `column` and `version` before it converts them (P33-08).

Stack overflow (P34-07, built 2026-12-31; the user put it before TG-01, after `bob-security-review-2026-12-31.md`):
- **Every target probes a large frame**, so a function can't step over the guard page below the stack onto other memory. On Windows, and in freestanding and UEFI code, LLVM calls `__chkstk` (§10.1). For Linux and macOS the probe is in the function's own code (`"probe-stack"="inline-asm"`, `codegen/stackProbes.cpp`), and a new target has to choose one or the other (`probesStackInCode`, `shared/target.h`).
- **On Linux and macOS running out of stack is a trap**, `bob: runtime trap: stack overflow` with exit 101, on the program's first thread and on those bob starts: a signal handler on a stack of its own (`platform/common/stackOverflow.cpp`). A library doesn't set it, as signals belong to the program that loads it.
- **On Windows it isn't a trap yet** (P34-10): the process ends with `0xC00000FD` and no message.

`Target` and build options **[Decided]** (`bob-proposal-target-and-build-options.md` §7):
- **A system's name arrives with its port** (TD2; user, 2026-12-31, against the proposal's first pick). `TargetOs` and `TargetArchitecture` hold only what this `bobc` can build for, so a `case` on them follows the ordinary rule: cover every member, or write `else`. When a port adds a name, each `case` that misses it becomes an error. `windows`, `linux`, `none` and `x64` are there from the start; `macos` and `arm64` came with the macOS port (merged 2026-12-31), and `Target isApple` with them, so TG-01 starts with all of these.
- **Among platform folders the most specific wins, and a tie is an error** (TD3; user, 2026-12-31; built with TG-04). `platform/<os>/<architecture>/`, then `<os>`, `apple`, `unix`, then the plain folder. A processor's folder (`platform/arm64/`) is neither more nor less specific than a system's or a family's: when both have the module, and `platform/<os>/<architecture>/` doesn't, it's an error that names the two files. Each searched folder is finished, its platform folders included, before the next `--module-path`.
- **`@[noalloc]` is checked on both sides of a decided condition** (TD4; user, 2026-12-31), so the promise is the same on every target. Only "not on this target" errors are held back in the unused side. Effects are worked out once, over both sides: a message that allocates only in its unused side keeps its reference counting, which is correct but slower. Revisit that if a benchmark shows it.
- **A build option is a constant marked `@[constant, buildOption]`** (TD5; user, 2026-12-31). Both words are written, since it's a constant in every other way; `buildOption` alone is an error with a fix-it. Its type is `bool`, a whole number, a range (`1 to: 10000`), `string` or a plain enum. To be built with TG-05; it isn't built yet, so `bobc` has no `buildOption` and no `--option=`.
- **Versions of a platform module must match in everything a caller can write** (TD6; user, 2026-12-31).
  - **The same in each:** the exported names and what kind of thing each is, message signatures as written (`CLong` matches `CLong`), public fields, superclass, protocols, a constant's type, the promises (`@[noalloc]`, `@[async]`, `@[open]`, what a message fails with), and the module's version number. An extra export in one of them is an error too.
  - **May differ:** what a type name stands for, a constant's value, private fields, whether a message keeps a parameter, and the code.
  - **When:** `--check-targets=` compares them and checks the whole program for each target, and `tools/check.py` runs it. An ordinary build doesn't look at the other versions. Interfaces write aliases out today (`int32`, not `CLong`), so comparing two `.bobi` files as `--compare-interface` does isn't enough. Built with TG-07 (2026-12-31), from the sources: `semantics.md`, "Checking for several systems", has the whole list.

Phase 8 choices (confirm or change): escape of blocks is inferred, no `@[escaping]`; capture is by reference everywhere (mutable captures of heap closures are boxed, read-only ones copied), and each loop pass declares a new variable; a block field with no initializer is required; a bare `block` is only inferred for parameters and initialized locals; `@[weak]`/`@[unowned]` are attributes, weak needs an optional type (inferred for `@[weak] x := …`), unowned fields are required; objects held weakly go on the heap; a destroyed object's memory lingers until its weak references are gone; `ifNotNil:` bindings are released when their block ends.

Phase 7 decisions: modules follow Object Pascal units (§11.5): export by `interface { }` / `implementation { }` sections, generated interfaces with fingerprints, unqualified names that clash into an error (decided). Phase 7 choices (confirm or change): `module` and `lib` build the same way (a static `.lib` plus `.bobi`); the interface is text in bob syntax rather than binary; versions follow semver (same major, at least the requested minor.patch); a unit's own declarations shadow imports; dictionary/hashtable constants in interfaces aren't supported yet (`extends` on imported classes is built since 2026-11-28, §4.8).

Phase 6 decisions: constants are declared `@[constant] NAME := expr;` or `@[constant] name: T := expr;` at unit level, always immutable and computed at compile time; other unit-level declarations are errors, leaving them free for mutable globals in phase 9 (decided); `RingBuffer of: T` keeps the §4.5 plan and is built as its own step (decided). Phase 6 choices (confirm or change): compile-time code doesn't see the variables of the message it's written in; `meta size` of a class is its object size, header included; `meta fields` is available only in compile-time code (FieldMeta objects can't be embedded); dictionary, hashtable and hash-set constants are rebuilt where they're used, while strings and arrays are shared read-only data; compile-time code is stopped after 20 seconds (docs/semantics.md).

Phase 5 choices (confirm or change): arrays are **0-based**; an empty string or container is a null pointer (no allocation), so only class optionals are nullable pointers and every other `T?` is `{present, value}`; strings are immutable (sharing makes COW unnecessary for them); enum and subrange variables start at the first member or low bound, not 0; an inferred container takes its element type from the **first** store, and later stores must match (no widening to a protocol after the fact); message parameters must annotate container element types until per-call-site specialisation exists; `for` over a dictionary or hashtable is an error (use `keys`, `values`, `keysAndValuesDo:`), while `do:` visits values; `string + x` needs a string on both sides (`printString` otherwise) (docs/semantics.md).

Still open:
1. ~~Can records have messages?~~ **Decided 2026-11-28:** yes, through `extends` only (§4.8). The record declaration stays a pure field layout.
2. Blocks as a unifying concept (§5.6): non-escaping closures are built (phase 3). Pre/post conditions, error handling and tasks were built since, as sections and messages of their own (§5.6 items 3 and 4, §10.4).
