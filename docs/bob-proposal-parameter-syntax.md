# bob — proposal: message parameter declarations

> **Built 2026-12-12 as Option B** (D7, P19-05): `msg at: (i: int64) put: (value: int32)`. The compact form from §7 was included: `dy: (int32)` when the name is the keyword. Results are written `-> T`, not `[T]`. Kept for the reasoning.

Status: draft for discussion, written against `main` at phase 8 (`2103f64`). Everything is **[Proposed]** unless marked **[Open]**. This comes out of a syntax review of `tests/programs/run`; the decision is partly a matter of taste, so §6 describes how to settle it by looking at real code rather than by argument.

## 1. Problem

A keyword message declaration today reads:

```
msg check: ok:bool id:int32 [int32]
```

That looks like three keyword parts. It is two keyword labels (`check:`, `id:`), a parameter name (`ok`) and two types. The grammar (`docs/grammar.md`, *Messages*) is consistent, but the page doesn't show it:

```
pattern  = identifier
         | binaryOperator keywordPart paramType
         | keywordPart keywordPart paramType
           { keywordPart [keywordPart] paramType }
paramType = typeTerm            # no unbracketed type messages
```

- The **first** parameter is always written in full form (`label: name:Type`).
- **Later** parameters are compact by default (`id:int32`: label and name are the same word) and full only to rename (`put: value:int32`).
- `ok:bool` and `id:int32` therefore look identical but mean different things.
- A parameter whose type is a type message must be bracketed, `nums:[array of: int32]`, because `int32 isFat:` would otherwise read as a type message followed by a keyword.

Both problems appear in every program (`@[static] msg main: args:array [int32]`) and in 98 `@[static]` messages across `tests/programs/run`.

One data point from the code: the interface writer (`src/semantic/interfaceWriter.cpp`, around lines 280–285) always emits the **full** form, `label: name:Type`, for every parameter. The compiler already treats the full form as canonical and the compact form as sugar.

## 2. Requirements

- Keep a call site and its declaration visibly parallel (`self at: 3 put: v` / `msg at: … put: …`). Selectors stay `at:put:`.
- Names may differ from labels (`put: value`).
- Type messages (`array of: int32`, `hashtable keys: K values: V`) and block types (`{ int32, int32 [int32] }`) must work as parameter types without extra bracket rules.
- Must be easy for tools to parse and to recover from errors (`docs/tooling.md`).
- Mechanical migration of existing code.

## 3. Options

All three use the same signatures. The first block is the current syntax.

```
msg check: ok:bool id:int32 [int32]
msg combine: a:int32 with: b:int32 using: f:{ int32, int32 [int32] } [int32]
msg sum: nums:[array of: int32] [int64]
msg at: i:int64 put: value:int32 [int32]
msg main: args:array [int32]
msg + other:Point [Point]
```

### Option A — keep the syntax, document it
Nothing changes except a style note and possibly a formatter rule. Zero migration. Both problems stay.

### Option B — parenthesised bindings **[Proposed]**
Every parameter is a label followed by a parenthesised `name: Type`:

```
msg check: (ok: bool) id: (n: int32) [int32]
msg combine: (a: int32) with: (b: int32) using: (f: { int32, int32 [int32] }) [int32]
msg sum: (nums: array of: int32) [int64]
msg at: (i: int64) put: (value: int32) [int32]
msg main: (args: array) [int32]
msg + (other: Point) [Point]
```

### Option C — Smalltalk-pure names plus a type list
Names are written as in Smalltalk, and the types follow as a positional list:

```
msg check: ok id: n (bool, int32) [int32]
msg combine: a with: b using: f (int32, int32, { int32, int32 [int32] }) [int32]
msg sum: nums (array of: int32) [int64]
msg at: i put: value (int64, int32) [int32]
msg + other (Point) [Point]
```

## 4. Comparison

| | A (status quo) | B (parenthesised) | C (names, then types) |
|---|---|---|---|
| Label versus name distinguishable | no | yes | yes |
| Type-message parameters need brackets | yes | **no** | no |
| One uniform shape for every parameter | no (two forms) | yes | yes |
| Types sit next to their names | yes | yes | **no** (matched by position) |
| Cost per parameter (characters) | 0 | about +6 | about +2 |
| Parser and error recovery | existing, with context rules | `(` marks every binding | positional list is hard to recover |
| Migration | none | mechanical | mechanical |

Option C reads most like Smalltalk but separates a type from its name; on a four-keyword message, matching them is easy to get wrong, and a missing type in the list is a confusing error. I'd drop it.

Option B costs a few characters per parameter and removes two of the three syntax rules that exist only to compensate (the first-parameter asymmetry and the bracket rule).

## 5. Specification for Option B

### 5.1 Grammar
```
pattern  = identifier                                    # unary:   msg increment
         | binaryOperator binding                        # binary:  msg + (other: Point)
         | keywordPart binding { keywordPart binding }   # keyword: msg at: (i: int64) put: (value: int32)
binding  = '(' identifier ':' type ')'
```
- `keywordPart` is unchanged: an identifier immediately followed by `:`.
- `type` is the full type production, so type messages and block types need no brackets: `(nums: array of: int32)`.
- The return type `[T]` and tuple return lists are unchanged.
- Tokens inside a binding are exactly the existing tokens. The only new rule is that a binding must start with `(`.

### 5.2 Semantics
- The **selector** is every keyword part's label, concatenated (`at:put:`). Names have no effect on it.
- **Names** must be unique within a declaration (existing rule). Labels may repeat only if the selector is still unambiguous, as today.
- A parameter's label and name may be the same word. `msg id: (id: int32)` is legal and is the normal case when they match.
- Protocol required messages (`msg area [int32];`), `@[static]`, `init` and the rest are unaffected.

### 5.3 Diagnostics
The old forms are not accepted. They get a precise error with a fix-it, so the diagnostics double as migration help:
- `parse.oldParameterSyntax`: "write `(ok: bool)`" (the fix-it rewrites `ok:bool` and the compact `isFat:bool` form).
- `parse.expectedBinding`: a keyword label not followed by `(`.

### 5.4 Tooling
- `bobSyntax`: `MessageParam` keeps `label`, `name` and `type` with the same ranges. The parser change is confined to the pattern code, and the lossless token stream is unaffected.
- `interfaceWriter.cpp` (lines ~280–285): emit `label: (name: Type)`. Every `.bobi` fingerprint changes once, which forces a rebuild of the module tests.
- JSON AST dump, `--explain-dispatch` and diagnostics print selectors, not signatures, so they don't change.

### 5.5 Not changed
Block literal parameters keep their current form, `{ :x: int32 | … }`. **[Open]** whether they should become `{ (x: int32) | … }` for consistency. I'd leave them: a block parameter has no label, so there is no role confusion.

## 6. Migration and decision procedure

1. **Codemod.** A small tool under `tools/` using `bobSyntax` (it already builds without LLVM, including on Linux). For each `MessageDecl`, rewrite the source ranges of its parameters into the new form, leaving everything else byte-for-byte. It then re-parses the output and checks that selector, parameter names, types and return types are identical to the original AST.
2. **Scope.** Every `.bob` under `tests/programs` (including `syntax/scratch`), the code blocks in `docs/*.md`, and source snippets embedded in `tests/*.cpp` (parser, semantic and end-to-end tests).
3. **Decide by reading.** Apply the codemod to `tests/programs/run` on a branch and read the diff. If the signatures look worse than the originals, stay on Option A; the cost was one afternoon.
4. **Cut over** with no transition period. There are no external users, and the fix-it diagnostics cover stray old code.

## 7. Open questions
- **[Open]** A compact binding `id: (int32)` for label = name. Left out so there is only one form; reconsider if `id: (id: int32)` proves irritating in practice. I'd measure how many declarations it would shorten before adding it.
- **[Open]** Whether `docs/design.md` §3.6 should keep showing the compact form as a historical note, or be rewritten outright.
- **[Open]** Whether the `type Name := …` and field declaration syntaxes (`x: int32;`) should be reviewed for the same role confusion. They currently use `name: Type` unparenthesised and are not ambiguous, so I'd leave them.

## 8. Not verified
I read the grammar document, the interface writer and the samples. I did not read the parser's pattern-parsing code in detail, so the exact set of parser functions to change is for you to confirm. I also did not count how many existing declarations use the compact form.
