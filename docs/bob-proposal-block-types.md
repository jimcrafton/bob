# bob: proposal — `block { … }` and `tuple [ … ]` for block and tuple types

**Extended 2026-12-28 (user): tuple types get a word in front too, `tuple [int32, string]`. See §10. Build both together.**

Written 2026-12-24 against `fae264e`. **Accepted by the user 2026-12-24: the word is required. Built 2026-12-28, with §10** (`grammar.md` § Types has the exact rules, `semantics.md` § Generics the one for `of:`). "Checked" means run through the parser and analyzer.

## 1. Problem
A block's type and a block's code are both written in bare braces:
```
msg sort: (before: { T, T -> bool }) { … }     # a type
dates sort: { [a, b] return a < b; };          # code
```
- The reader has to work out from the position which one it is.
- `{ T, T -> bool }` can be misread as "a `T`, then something from `T` to `bool`".
- Two forms that look alike differ in meaning. `{ a: T, b: T -> bool }` takes two values. `{ [a: T, b: T] -> bool }` takes one, a tuple.

## 2. Proposal
Put the word `block` in front of every block type.

**The rule: `block { … }` describes a block. Bare `{ … }` is code.**

| Written | Means | Today |
|---|---|---|
| `block` | A block whose shape is worked out from use | Exists, message parameters only |
| `block { T, T -> bool }` | A block with this shape | **New.** Now `{ T, T -> bool }` |
| `cFunction { T, T -> bool }` | A C function with this shape | Exists |

Only the word in front is new. What goes inside the braces doesn't change.

## 3. In use
```
msg sort: (before: block { T, T -> bool }) { … }
msg sort: (before: block { a: T, b: T -> bool }) { … }    # with labels
msg adder: (n: int32) -> block { int32 -> int32 } { … }   # as a result
onClick: block { int32 }?;                                 # optional field
handlers: array of: block { int32 };                       # in a container
type Order := block { Date, Date -> bool };                # named
type ByteHandler := @[noalloc] block { uint8 };            # with an attribute
task: block { };                                           # no parameters, no result
```

## 4. Rules
1. **The word is required.** If it were optional, readers would meet both forms and couldn't rely on the rule.
2. **Bare `block` stays as it is:** only for message parameters, with the shape inferred.
3. **`block` followed by `{` in a type position always starts a shape.** Nothing valid is lost. The one place this could clash is `msg f -> block { … }`, where the braces are the body today, and a bare `block` result is already an error (checked).
4. **No new reserved word.** `block` is already a type name and can't be used for a variable (checked).
5. **Attributes** go before the word, as they go before the braces today.

## 5. Migration
- A bare `{` in a type position becomes an error, `parse.blockTypeWord`: "a block type starts with 'block': 'block { int32 -> bool }'". The fix-it inserts `block `.
- The parser already knows when it is reading a type, so `bobc --fix` can make the change without guessing. It still parses the old form, so one run fixes a whole file.
- **Size:** 41 block types in 16 of the 171 sample `.bob` files, counted from the syntax tree. The 18 `cFunction` types don't change. One file that doesn't parse on purpose wasn't counted. Code inside the C++ tests and the docs is extra.

## 6. Work
| Part | Change | Size |
|---|---|---|
| Parser | Accept `block {` where it accepts `cFunction {`; report the bare form | S |
| Printing types | Type names in error messages and `.bobi` files gain the word | S |
| Interfaces | `.bobi` text changes, so every module is recompiled once | — |
| Messages | Several errors suggest `such as '{ int32 -> bool }'` | S |
| Docs | `bob.md`, `grammar.md`, `semantics.md`, `design.md` §3.5a and §5.5 | S |
| Tests | Convert the samples and the programs inside the C++ tests; add a migration test | S |

The analyzer and code generation don't change, because the syntax tree stays the same.

**Check while building:** a block type inside a type message that is written in an expression. Those are read by a different path from ordinary types.

## 7. For and against
**For**
- One word tells you whether you're reading a type or code.
- It completes a family bob already has: `block`, `block { }`, `cFunction { }`.
- The change is mechanical, and cheaper now than after the newui port.

**Against**
- Six more characters at each use. A named type avoids repeating long ones.
- Another conversion soon after phase 19's.
- Nested shapes get longer: `block { int32 -> block { int32 -> int32 } }`.

## 8. Other forms considered
| Form | Why not |
|---|---|
| Parentheses: `(T, T) -> bool` | Common elsewhere, but parentheses aren't allowed in bob types, and parameters already sit inside a pair: `(before: (T, T) -> bool)` |
| `{ [a: T, b: T] -> bool }` | Already means a block taking one tuple (`block { tuple [a: T, b: T] -> bool }` after §10) |
| `block [T, T] -> bool` | Brackets already mean tuples in types, and the end of the type is less clear before a message body |
| A new word such as `closure` | A second name for what bob already calls a block |

## 10. Tuple types: `tuple [ … ]` (user, 2026-12-28)

### Problem
Brackets in a type mean several things, and a reader can't tell which:
```
pairs: array of: [int32, string];                  # a tuple? or two kinds of item?
cache: Cache of: [string, Image];                  # a list: one item for each blank
moved: Delegate of: [sender: View, at: Point];     # a tuple: it fills the one blank
```
The last two look the same and mean different things, depending on how many blanks the generic has.

### The rule
**`tuple [ … ]` describes a tuple. The word is required wherever a tuple type is written.**
```
pairs: array of: tuple [int32, string];
index: hashtable keys: tuple [name: string, owner: uint64] values: Prop;
moved: Delegate of: tuple [sender: View, at: Point];
msg minMax -> tuple [low: int32, high: int32] { … }
msg sort: (before: block { tuple [a: T, b: T] -> bool }) { … }      # a block taking one tuple
maybe: tuple [int32, string]?;
```
1. **Tuple values don't change:** `[1, "one"]`, `[id: 1, name: "one"]`. Neither do patterns (`[a, b] := t;`, `for [k, v] in …`) or a block's parameter list.
2. **In a type, brackets without the word** are now only:
   - a list with one item for each blank: `Cache of: [string, Image]`, `RingBuffer of: [Packet, 64]`
   - grouping around one type: `array of: [array of: int32]`, `[array of: Dog]?`
   - the range of a fixed array: `by: [0 to: 3]`
3. **A generic with one blank no longer takes a bare list whole.** `Delegate of: [sender: View, at: Point]` is an error: "'Delegate' has one blank; to fill it with a tuple, write 'tuple [sender: View, at: Point]'".
4. `tuple` is special only before `[` in a type, so it stays usable as a name. No sample code uses it as one.

### Migration
- A bare tuple type becomes `parse.tupleTypeWord`, with a fix-it that inserts `tuple `. It's still parsed, so one `--fix` run converts a file (two if it also has rule 3's error, which the analyzer reports).
- After `of:` with a list, the parser can't tell a list from a tuple, because it doesn't know how many blanks the generic has. That one case has to be reported by the analyzer (rule 3), with the same fix-it. For the built-in containers the parser does know, since they never take a list.
- **Size:** 55 tuple types in 16 sample files on the `generics` branch, counted from the syntax tree, plus the C++ tests and docs.
- Printed types change as for blocks: errors, `.bobi` files, hover and debugger names.

### Considered and dropped
| Form | Why not |
|---|---|
| Round brackets: `(int32, string)` | They surround every message parameter already: `(p: (int32, string))` |
| Making tuples in containers name their parts | Clearer, but still looks like a list of blanks |
| Filling several blanks by label: `Cache Key: string Value: Image` | Not needed once a tuple says what it is |

## 9. Decisions
| ID | Question | Decided (user, 2026-12-24) |
|---|---|---|
| B1 | Add `block` in front of block types? | Yes |
| B2 | Required or optional? | Required |
| B4 | `tuple [ … ]` for tuple types? | Yes, required everywhere (2026-12-28, §10) |
| B3 | When? | Before phase 21. **Overtaken:** by 2026-12-27 (`89dc276`) phases 21–26 and part of 27 were done without this change, and generics steps 1–5 on their branch. Suggested now: do it on `main` right after `generics` is merged, so the generics code is converted in the same pass. **`generics` was merged 2026-12-28 (`14b74b3`), so this can start.** Built 2026-12-28 |
