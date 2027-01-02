# bob semantics (as implemented)

What the analyzer (`bobSemantic`, `src/semantic`) and code generator (`src/compiler/codegen`) accept and produce as of 2027-01-01 (phase 33, generics, sorting, `Target` and platform folders, the macOS arm64 port, and steps 0 to 3 of the Linux port with LX-12 of step 4). `docs/design.md` is the intent; this file is the current behaviour. Anything not listed here is an error, usually `sema.unsupported` ("isn't supported yet") where it's planned.

## Limits
These keep every analysis inside an 8 MB stack, in Debug and Release alike (`docs/grammar.md` "Limits" has the parser's).
- **Depth:** checking goes at most 1200 nested steps deep (`sema.tooDeep`, once per analysis). A step is an expression inside another, or a declaration that has to be resolved because another uses it; a statement or a message body counts two. Chains of messages that send each other and of constants that use each other don't add up, however long: `checkLongChains` checks the far end first. A loop of messages adds up, and so does a chain of types, classes, protocols or handles where each comes before the one it needs.
- **Values:** a record or payload enum holds values at most 256 levels deep and 65,536 values in all, counting those in the records, tuples and enums it holds. A fixed array counts as one element. Past that it's `sema.typeTooLarge`.
- **Type names:** a type takes at most 10,000 characters to write out (`sema.typeTooLarge`), since tuples of tuples can double at each step.
- **Records:** a record that holds itself by value, directly or through an optional, a tuple, a fixed array or another record, is `sema.recursiveRecord`; `[pointer to: R]?` can point to another one.
- **Constructor messages:** one can't make a class with more than 64 fields, inherited ones included (`sema.unsupported`).

## Attributes
- An attribute bob doesn't read anywhere is `sema.unknownAttribute` (the list is the canonical order in `docs/tooling.md`), so a misspelling can't be silently ignored. A known attribute where it isn't taken is `sema.unsupported` or `sema.invalidAttribute`.

## Programs and messages
- An executable is a `program name, version { … }` unit. A `msg` written at unit level (in a module, also inside its `interface { }` or `implementation { }`) is the unit's own message, **class-side** by nature, with no `@[static]` (design §3.6, D6). Inside them `self` is the program, so `self fact: 5` and `factorial fact: 5` are the same direct call. In a namespace a message is `sema.invalidNamespace`.
- The old spellings, `extends name { … }` around them and `@[static]` on each, are migration errors (`parse.unitExtends`, `parse.unitMessageStatic`) whose fix-its `bobc --fix` applies (grammar.md, "Unit messages: the old spellings").
- The entry point is `msg main: (args: array) -> int32` (or `msg main -> int32`). A program that acts through reflection adds a Reflector: `main: (r: Reflector)` or `main: (args: array) reflector: (r: Reflector)` (see **Reflection**). Its return value is the process exit code. `args` is an `array of: string` holding the command-line arguments after the program name.
  - **On Linux and macOS** (`--target=linux`, `--target=macos`): an exit code is one byte, so whoever started the program sees the result modulo 256 (-1 is 255). Arguments that aren't UTF-8 get U+FFFD for each invalid byte. Writing to a pipe nobody reads doesn't end the program (`SIGPIPE` is ignored). `main:`'s return ends with libc's `exit`, so C libraries clean up; a trap ends at once, without that.
- Messages are compiled to internal LLVM functions named `bob.<program>.<selector>`. The runtime calls `bobMain`, which the compiler generates.
- **Parameters and `for` loop variables are read-only.** Assigning to them is `sema.assignToReadOnly`.
- A message with a return type must return on every path (`sema.missingReturn`). `loop { }` without a `break` counts as returning.

## Types
| Type | Notes |
|---|---|
| `bool` | `true`, `false` |
| `int8 int16 int32 int64`, `uint8 … uint64` | `byte` = `uint8`, `intptr`/`uintptr` = 64-bit |
| `real32 real64` | IEEE |
| `real64x2 real64x4 real32x4 real32x8` | vectors of reals, see [Vectors](#vectors-p12-23-design-610) |
| records | value types, C layout in declaration order, `inherits` places the base fields first, `@[packed]` and `@[align: n]` supported, see [Alignment](#alignment-phase-9b) |
| tuples | see [Tuples](#tuples-phase-17-design-36-d1) |
| blocks | closures, see [Blocks](#blocks-phase-3-escaping-in-phase-8) |
| classes, protocols, `C?` | references, see [Classes](#classes-protocols-and-arc-phase-4) |
| enums, subranges, named types | see [Enums](#enums-subranges-and-named-types-phase-5) |
| enums with payloads | see [Payload enums](#payload-enums-phase-13-proposalsmd-3) |
| `T?` | optionals of any value type, see [Optionals](#optionals-phase-5) |
| `string`, `char` | see [Strings](#strings-phase-5) |
| `array`, `dictionary`, `hashtable`, `set`, fixed arrays | see [Containers](#containers-phase-5) |
| `pointer to: T`, `volatilePointer to: T`, `slice of: T` | see [Pointers and slices](#pointers-and-slices-phase-9a-design-65) |
| `cFunction { … }`, `type H := opaque;` | C function pointers and handles, see [C functions](#c-functions-phase-9c-design-66) |
| classes, records and enums of a `generic` block | see [Generics](#generics-docsbob-proposal-genericsmd) |

Not yet: `int128`, distinct record and class types.

### Implicit conversions
Only lossless ones: a wider integer of the same signedness, an unsigned integer to a strictly wider signed one, `real32` to `real64`. Everything else is explicit.

### Literals
An untyped literal takes its type from context: the declared type, the parameter type, or the other operand (`x + 1`, `1 + x`, `3000000000 + big`). Otherwise integers default to `int32` and reals to `real64`. A literal that doesn't fit its type is `sema.literalOutOfRange`. Suffixes force a type: `10u8`, `5i64`, `2.0r32`.

### Variables
- `x: T;` is zero-initialised. `x: T := e;` initialises it.
- `x := e;` with an unknown `x` declares it with the type of `e`. `e` is checked first, so `x := x + 1` with an unknown `x` is `sema.undeclared`. Assigning to an existing name never redeclares it.
- Names can't be redeclared in the same scope. An explicit declaration in an inner block may shadow an outer variable.
- A value with no runtime type (a type name, the program, a send that gives nothing, such as `check that:` or an `ifNotNil:` whose block returns no value) can't initialise an inferred variable (`sema.cannotInfer`). A message with no result answers its receiver there, or is `sema.noInstance` when there's none ("Sends with no result").
- **`_ := e;`** works `e` out and lets the value go at the end of the statement (P33-01). `_` isn't a variable: reading it is `sema.undeclared`, and giving it a type, an attribute or no value (`_: int32 := e;`, `@[weak] _ := e;`) is `sema.invalidDiscard`. `_ := nil;` is `sema.cannotInfer`, and `_ := async x foo;` is `sema.droppedFailure` when the task can fail, as without the `_ :=`.

#### Variables nobody reads
`sema.unusedLocal` (P33-01) is a warning for a local variable that nothing reads, which is what a misspelt name in an assignment makes: `coutn := 5;` declares a new variable.
- **One read anywhere is enough**, in a block that captures the variable too. A last value that nobody reads isn't reported.
- **Not a read:** assigning to the variable, and a statement that only changes it, such as `xs add: 1;` or `n incr;`.
- **Left out:** parameters, block parameters, loop variables, and a variable whose value may do something when it's let go: an object with a `destroy`, a `File` or a `Library`, or anything that may hold one, subclasses included. In a generic block a value of a blank type counts as one of those.
- A generic block is looked at once, where it's written, not for each type that fills it in.
- The check runs only when the unit has no errors, since an error may hide the code that would have read the variable.
- There's no fix-it: `bobc --fix` would turn a typo into `_ := …` and hide it. When the variable is a task that can fail, the message says to `wait` for it instead, because `_ :=` would drop its failure.
- `bobc --warnings-as-errors` makes this and every other warning an error, and nothing is built (P33-10).

## Expressions
| Form | Operand types | Result |
|---|---|---|
| `+ - * /` | numeric, both sides converted to their common type | common type |
| `%` | integers | common type |
| `and`, `or`, `xor` | integers | common type, **bitwise** |
| `= <> < <= > >=` | numeric (`=` and `<>` also on `bool`) | `bool`; for reals `<>` is true when either side is NaN |
| `and`, `or`, `xor` | `bool` | `bool`; `and`/`or` **short-circuit** |
| `x negated`, `x abs` | signed integer or real (`abs` also unsigned) | same |
| `x hash` | anything that can be a key ([below](#hash-gn10)) | `uint64` |
| `x sqrt` | real (an integer is `sema.typeMismatch`, convert it with `asReal64`) | same; the LLVM `sqrt` intrinsic (one `sqrtsd`/`sqrtss`, no libm), IEEE correctly rounded, NaN below zero |
| `b isFalse` | `bool` | `bool`, the negation (`b not` is `sema.oldNot` with a fix-it, P19-04c) |
| `x asInt8 … asUInt64 asReal32 asReal64` | numeric | target type, **checked** |
| `a max: b`, `a min: b` | numeric | common type |
| `a wrapAdd:`/`wrapSub:`/`wrapMul: b` | integers | always wraps |
| `a satAdd:`/`satSub:`/`satMul: b` | integers | always saturates |
| `x shl n`, `x shr n` | integer value, any integer amount | value's type; `shr` is arithmetic for signed types |
| `Point x: 1 y: 2` | every field, in declaration order | the record |
| `p.x` | record | field type; assignable when `p` is a variable |
| `self m: …`, `prog m: …` | per the message's parameter types | its return type |

**Evaluation order** is left to right: a binary operator's left operand before its right, a send's receiver before its arguments, and keyword arguments in order. A failing left operand leaves the expression before the right one runs. (Before P14-06 arithmetic, comparisons and shifts ran their right operand first, because the code generator passed both operands to one C++ call. `run/evaluationOrder.bob` pins the order down.)


## Sends with no result (D16, P19-07)
A send whose message declares no result answers the instance the message operates on, when its value is used (`SendInfo::answers`, `answerInstance`). Used as a statement (also through `unsafe ( )` or with an `ifFailed { }` clause) it answers nothing and its code is unchanged.
- **What it answers:**
  - an instance message (direct, vtable, protocol, extension): the receiver, with its static type at the send; `super m` answers `self`;
  - a class-side message of a class: the class, a `Class of: Counter`, as `Counter` by itself gives, so `(Counter hello) hello` works (see "Class values");
  - running a block with no result: the block;
  - a built-in message (`xs add: 3`, `at:put:`, `do:`, `timesRepeat:`, `f write: s`, `t wait` on a bare `Task`, `slots acquire`): the receiver.
- **Value types.** A record or other value type answers the copy that was `self`, or after a `@[mutating]` message the updated value. A container or bit set answers its value after the change, independent of the variable from then on; `(xs add: 1) add: 2` is still `sema.notAssignable`. `xs do: { … }` answers the collection the loop ran over, even if the body assigned `xs`.
- **`sema.noInstance`:** the value is used but there's nothing to answer: a unit's own message, a class-side message of a type that isn't a class, `Console printLine:` and the like, a C function with no result, a `@[deferred]` message. An `@[async]` send answers its `Task` as before.
- **Unchanged:** an in-place block that must give a value needs `return` (`sema.missingBlockValue`), `check that:` is a statement, and `perform:` answers only what the context asks for.
- **Failing sends.** With the value used, the `ifFailed { }` clause gives a value of the receiver's type or leaves, as for any send with a result.
- **`{ return c bump; }`** answers `c`, so an inferred block type gets a result there.
- **Code.** The receiver is evaluated once. The callee still returns nothing; the caller retains its own reference for the value. Escape analysis treats the receiver as going wherever the send's value goes, so `return c bump;` keeps `c` off the stack.

## `if` expressions (D17, P19-04a)
`x := if c { a } else { b };`, with `else if` chains ending in `else` (`IfExpr`, grammar.md).
- **Type.** Each arm is checked with the expected type, if there is one. With one, the result is that type when every arm fits it (`x: Node? := if c { nil } else { n }`). Otherwise it's the arms' common type (`commonType`), where `nil` and a reference give its optional (`if c { nil } else { n }` is `Node?`). Errors: no common type (`sema.typeMismatch`), an arm with no value (`sema.armValue`, or `sema.noInstance` for a send that answers nothing), every arm `nil` (`sema.cannotInfer`), every arm `fail` (`sema.armValue`). The condition is `sema.conditionNotBool` as for the statement.
- **A `fail` arm** leaves (to the `error` section, or out of the message); it gives no value, so it doesn't take part in the type.
- **Narrowing.** The condition's facts reach the arms as for the `if` statement (`if o <> nil { o + 1 } else { 0 }`); nothing proved inside an arm survives the expression.
- **Code.** The condition branches to each arm; each arm's value is made owned and converted to the result type, its temporaries released at the end of the arm, and a phi joins them. The expression's value is owned (+1), like a send's. Escape analysis passes the expression's effect to each arm.

## `case` expressions (D17, P19-04b)
`label := case t of { Token number: { [n] "\(n)" }  Token open: { "(" } } else { "?" };`
- **The case statement's rules.** It is checked and compiled by the case statement's own code (integers, enums and subranges, payload enums): the same labels, ranges, overlaps, payload bindings (`[n]`, the payload enum's only) and coverage, so `else` is needed unless every member is covered (`sema.caseNotExhaustive`). Each entry's body (and the else) is one arm's value; the analyzer and code generator take it through a hook (`checkCaseBody`/`checkCaseElse`, `emitCaseBody`/`emitCaseValue`) that applies only to the `CaseStmt` the expression wraps, so a block inside an arm can still hold a `case` statement.
- **Type** as for `if` expressions (above): every arm's value with the expected type, or their common type; `fail` arms don't count.
- **Code.** The arms store their owned value in one slot, loaded after the case; the value is owned, like a send's.

## Statements
`if`/`else if`/`else`, `while`, `loop`, `break`, `continue`, `return`, statement groups, and:
- `for i in a to: b { … }` visits `a`…`b` inclusive (nothing if `a > b`), and it's correct up to the type's maximum (`250u8 to: 255u8`). The bounds must be integers. The loop variable has their common type, or the declared type (`for b: uint8 in …`). Intervals aren't values yet: `k := 1 to: 3` is `sema.intervalOutsideFor`. `for` also iterates enums, subranges, enum intervals (`Color red to: Color blue`), string views, containers (below) and objects whose class has a `do:` (next item).
- **`for x in obj` over a class's `do:`** (P19-09, design §5.5 D19). When `obj` is a class instance and its class has a `do:` (its own, inherited, or a protocol's default), the loop runs as the send `obj do: { [x] body }`. The `do:` is user code; it passes each element to the block and **stops when the block answers false**:
  ```bob
  msg do: (f: block { int32 -> bool }) {
      for v in items {
          if (f run: v) isFalse {
              return;
          }
      }
  }
  ```
  - **Which `do:`.** Its argument must be a block with one parameter that answers `bool`, else `sema.notIterable` ("so that 'do:' must take a block with one parameter that answers 'bool' (true carries on, false stops)"). The loop variable gets the parameter's type. With a written type (`for n: int32 in bag`) it must be exactly that type (`sema.typeMismatch`). A `do:` taking plain `block` doesn't work: plain-block inference gives `f run: v` no result, so the block is inferred as `block { T }` and the loop is `sema.notIterable` even with a written type; declare the parameter `block { T -> bool }`. (`checkForDoBody` also reports `sema.cannotInferBlock`, "write it: 'for x: T in …'", if the `do:` parameter has no type at all, which nothing reaches today.) Built-in iterables (intervals, enums, collections, views…) are matched first, so this only applies to class instances; any other type stays `sema.notIterable`, whose message now also suggests giving the class such a `do:`.
  - **One name.** A destructuring pattern (`for [a, b] in obj`) is `sema.notIterable`; destructure inside the body.
  - **The body keeps loop meaning,** even though it runs inside the block:
    - reaching the end, or `continue`, makes the block answer `true`;
    - `break` makes it answer `false`;
    - `return` (with or without a value) leaves the **enclosing message or block**, not the `do:` block. The value is stored in a hidden result variable of the enclosing function, the block answers `false`, and when `do:` comes back the loop returns the stored value (moved out, so it isn't released twice). In a `for … in` over a `do:` nested inside another, the `return` hands the value on through each loop in turn. Inside an inferred block, the result variable takes the block's inferred result type.
  - **Hidden state.** The loop keeps three hidden locals in the enclosing function: the subject (its own reference to `obj`, evaluated once), the result, and a state: 0 running, 1 after `break`, 2 after `return`, 3 once `do:` has come back. Whatever `do:` itself answers is discarded.
  - **Running the body after it stopped traps.** If `do:` runs the block again after it answered false, or after the loop ended (for example a `do:` that stored the block and runs it later), the block traps: `bob: runtime trap: a 'do:' ran a for loop's body after the loop stopped`, exit 101 (`abi::TrapReason::loopBodyAfterStop`, 28).
  - **Not yet in the body:** `fail` is `sema.failInBlock` ("set a variable and 'break', then fail after the loop"), and a failing send without a handler is `sema.unhandledFailure` ("handle it here with 'ifFailed { [e] … }'"). Carrying a failure out would need the same store-and-leave route as `return`.
  - The block is an ordinary block function (not inlined), so `do:` is a real send; escape analysis decides as usual whether its environment stays on the stack. The loop variable is read-only, and narrowed variables that can be assigned stop being narrowed inside the body.
- `case x of { … } else { … }` on integers and `char`. Labels are integer literals or `(lo to: hi)` ranges and must not overlap (`sema.overlappingCaseLabels`); a `char` is matched by its number too (`97`, not `'a'`), and a constant's name isn't a label (`sema.caseLabelNotConstant`). Several labels share an entry with commas (`1, 2: { … }`). Because an integer can't be covered completely, `else` is required (`sema.caseNotExhaustive`). A `case` over an enum or a subrange can cover every value and leave `else` out (below). Entries don't bind values (`sema.invalidCaseBinding`), except on a payload enum (see Payload enums) and where they name types (see "`case` over classes").

## Blocks (phase 3, escaping in phase 8)
- **Values.** `{ [a, b] statements }` is a closure. Its parameters are the bracketed list after `{` (none: no brackets). It answers a value only through `return`, so `{ [i: int32] return i * i; }` answers `i * i` ("Every block is a function", below).
- **Running one (D18, P19-08a): `run` and `run:`.** `b run` runs a block with no parameters, `b run: x` one with one parameter, and `b run: [x, y]` one with several. The list is written where the call is and shaped like the parameter list: its elements are passed one per parameter, and no list or tuple is built (`SendInfo::arguments` holds the element nodes). A one-parameter block gets its argument whole, even a list or tuple (`first run: [x: 1, y: 2]` passes one tuple). A labelled list (`[width: 3, height: 4]`) is accepted for several parameters; on a labelled block its labels are checked (below). Errors, all `sema.blockArity`: `run:` on a block with no parameters ("send it 'run'"), and for several parameters an argument that isn't a list or a list of the wrong length ("needs a list of 2, such as 'run: [a, b]'"). A tuple *value* (a variable) doesn't spread: write the list, or destructure first. A plain `block` parameter takes its arity from the first `run:` it meets: a list of two or more means that many parameters, anything else one.
- **Labelled block types (D18, P19-08b).** `block { width: int32, height: int32 -> int32 }` labels the parameters (all or none, grammar.md). The labels are part of the type (`Type::labels`; `typeName` and interfaces print them) and follow D1's tuple rules:
  - A labelled block converts to the unlabelled shape (`plain: block { int32, int32 -> int32 } := area`), never back: an unlabelled block, or one with other labels, where a labelled one is expected is `sema.typeMismatch`.
  - A block literal takes its labels from the expected type; its own parameter names are just local names (`area: Area := { [w, h] return w * h; }`).
  - **The shorthand send.** Where the receiver's static type is labelled, the labels as a selector run it: `area width: 3 height: 4` is `area run: [width: 3, height: 4]`, one argument per part, in order (`block { side: int32 -> int32 }` gives `square side: 9`). Any other order or selector is the ordinary `sema.unknownMessage`. A block with no parameters has no shorthand.
  - `run:` with a labelled list on a labelled block must use its labels, in order (`sema.typeMismatch`, "the list's labels must be those, in order"); an unlabelled list is positional, and any list suits an unlabelled block.
  - `sema.blockLabel`: a label `run` (every block runs with `run`/`run:`), a repeated label, or labels on a `cFunction` type (C functions have no labels).
  - Containers of blocks are keyed by shape and labels together, so `array of: block { width: int32 -> int32 }` keeps its labels.
  - Python: `Type.parameters` gives a block's or C function's parameters as `(label, type)`, with `''` when unlabelled.
- **Explicit context entries (D18, P19-08c).** `{ … } context: [count: 0]` gives the block variables of its own, for state kept between runs or a snapshot of a value when the block is made (C++ `[count = 0]() mutable`):
  ```bob
  msg counter -> block { -> int32 } {
      return { count := count + 1; return count; } context: [count: 0];
  }
  ```
  - Only directly on a block literal (`context:` on anything else is an ordinary send). The argument is a named list; each entry's type is its initializer's type (`sema.blockContext` for an unnamed list, a repeated name, a name that is also one of the block's parameters, `nil` alone, or a value that can't be held).
  - **How it works.** Each entry is a hidden local of the enclosing function (`" context<send id>.<name>"`), set from its initializer each time the `context:` send runs, which is where the block is made; inside the block (only there) the entry's name means that local. The block captures it like any variable, so the usual rules give the meaning: a stack block works on it in place, a heap closure keeps it (boxed when the block assigns it, so the state survives the message that made it), and each pass of a loop makes a new one. An entry with an outer variable's name shadows it inside the block, which is how a snapshot is written: `{ return n; } context: [n: n]`. The context isn't part of the block's type.
  - `SemanticModel::blockContexts` (by the send's id) gives each send's entry names, hidden locals and initializers; the send's kind is `blockContext`, its type the block's. Code generation stores the entries, then makes the block.
  - A started block (`start:`) copies what it captures and can't assign it (`sema.startedBlockAssigns`), so a context entry there is a snapshot only.
- **`value`, `value:`, `value:value:` (before D18)** on a block or a C function pointer is `sema.blockValue` with a fix-it: `value` → `run`, `value: x` → `run: x`, `value: x value: y` → `run: [x, y]` (with the source text, as `bobc --fix` has it, the spaces around each `value:` go too). The send is still checked as a run, so nothing else is reported. `value` on anything else (enums, `char`, handles, distinct types, a task's `t value`) is unchanged.
- **Types** are written as `block` and braces when needed, with the result after `->`: `block { int32, int32 -> bool }`, `block { int32 }` (no result), `block { -> int32 }` (no parameters), `block { }` (neither), or plain `block` (inferred, below). A message returning a block writes it after its own arrow: `msg adder: (n: int32) -> block { int32 -> int32 }`. The old `[block takes: … returns: …]` form is `sema.invalidBlockType`.
- **Named block types.** `type Transform := block { int32 -> int32 };` names a shape, so `msg adder: (n: int32) -> Transform` reads better than nesting braces in brackets. A named block type (or optional block, `type Handler := block { -> int32 }?;`) is always an alias, with or without `@[alias]`: blocks match by shape, so any block of that shape is a `Transform`. `type B := block;` is `sema.cannotInferBlock`. Exported ones appear in interfaces as `@[alias] type …`.
- **Inference.**
  - A message parameter typed plain `block` gets its type from how the body uses it. `f run: x` fixes the parameter types, and a result used as `int32` fixes the result. Passing it to another message's block parameter fixes it from there.
  - If the body doesn't pin it down (never invoked, or only in a cycle of messages), you get `sema.cannotInferBlock`, asking for the annotation.
  - A block literal's parameter types come from the expected block type. Without one, write them, as in `{ [i: int32] … }`.
  - A local declared `b: block := …` takes its type from the initializer.
  - A bare `block` can't be a message's return type, a field type or `block?`, since nothing there can infer it (`sema.cannotInferBlock`, `sema.invalidOptional`).
- **Capture by reference.** A block reads and writes the variables it uses from enclosing code directly, whether or not it escapes.
- **Escaping (phase 8).** A block can be returned, stored in a class field (`onPress: block { int32 -> int32 };`, or optional `block { … }?`), stored in a local, and passed on. There's no `@[escaping]` annotation: escape is inferred by the same whole-program analysis that places objects on the stack (below).
  - A block whose value never outlives the frame that creates it keeps a **stack environment**: a record of pointers to the captured variables, with no allocation (`SemanticModel::stackBlocks`).
  - Any other block is a **heap closure**: a reference-counted object holding its captures. It escapes when it's returned (also from another block), stored in a field, passed to a message that keeps that parameter, passed to a block, captured by a heap closure, or assigned to a variable declared in another function or outside the loop that creates it. `SemanticModel::blockEscapes` records why.
  - A heap closure **copies** read-only captures (parameters, `self`, loop variables, `ifNotNil:` bindings) and retains them. A mutable variable it captures is **boxed**: it lives in a small heap object shared by the frame and every closure that captures it, so all of them see the same variable (`SemanticModel::boxedLocals`). A variable declared inside a loop gets a new box on each pass, so closures made in different passes don't share it.
  - Whatever a heap closure captures escapes with it: a captured object goes on the heap, a captured `self` or parameter counts as kept in the message's escape summary.
  - Blocks hold a reference, so a record can't have a block field (`sema.referenceInRecord`).
  - **Containers of blocks.** A block can be an array element or a dictionary or hashtable value: `ops: array of: block { int32 -> int32 }`. A block literal stored into one takes its parameter types from the element type (`ops add: { [x] return x + 1; }`), and so does each element of a literal assigned to one.
    - A bare container can infer a block element type from the first block stored, as long as that block writes its parameter types (`later add: { [x: int32] return x; }`). Otherwise it's `sema.cannotInferBlock`.
    - A stored block escapes, so it's a heap closure. Its captures stay by reference.
    - The shape must be written out; bare `block` is `sema.invalidElementType`.
    - Blocks can't be keys or set elements (`sema.invalidKeyType`), can't use `includes:` (blocks have no `=`), and can't be fixed-array elements (`sema.invalidElementType`: a fixed array starts defaulted and a block has no default).
    - Blocks match by shape, so every block of the same shape stands for one element type (`TypeTable::blockShape`): `array of: block { int32 -> int32 }` is one type wherever it's written, across modules too.
  - A class field of block type with no initializer is **required**: the constructor message must pass it (`Button onPress: { … }`). A private one needs an initializer.
- **Values and ARC.** A block value is `{function, environment}`, and block values are reference counted like strings: copying retains the environment, dropping it releases it. A stack environment carries the immortal flag, so those calls return at once, and a block that captures nothing has a null environment.
- **Inlined messages.** These compile to plain branches and loops, with no closure:
  - `a to: b do: { [i] … }` behaves like `for i in a to: b`.
  - `n timesRepeat: { … }`.

  Non-literal arguments are `sema.inlinedNeedsBlock`. Their blocks are still blocks: a bare `return;` ends one pass, and `break`/`continue` can't leave them (`sema.jumpLeavesBlock`, below).
- **The `ifTrue:` family is gone** (D17, P19-04c). `ifTrue:`, `ifFalse:`, `ifTrue:ifFalse:` and `ifFalse:ifTrue:` sent to a `bool` are `sema.oldIfTrue`; a class's own message of that name is an ordinary send. The analyzer still checks the blocks (so other errors in them are reported) but nothing compiles. With the source text, the error carries fix-its, which `bobc --fix` applies:
  - used as a statement, or with no value: `(n > 1) ifTrue: { … }` → `if n > 1 { … }`, `c ifTrue: { … } ifFalse: { … }` → `if c { … } else { … }`;
  - its value used: `x := c ifTrue: { a } ifFalse: { b };` → `x := if c { a } else { b };`, the `;` after an arm's expression dropped; as the value of an `ifFailed { }` clause the `if` is parenthesised, since at a statement's start `if` is the statement: `ifFailed { [e] (if e = E bad { 1 } else { 2 }) }`;
  - `ifFalse:` negates with `isFalse`: `c ifFalse: { … }` → `if c isFalse { … }`, with parentheses when the condition is a binary or keyword send (`if (a = b) isFalse { … }`);
  - the receiver's parentheses go (`if a = b`) unless it holds a block, where a condition needs them.

  Where the value is used and an arm has statements, the error has no fix-it: write the `if` statement and assign or `return` in each branch.
- **`not` is gone** too: `b not` on a `bool` is `sema.oldNot`, fixed to `b isFalse`.
- **Every block is a function** (D4, design §5.5 and §3.5a; P19-01, built 2026-12-20). An inlined block (`ifNil:`/`ifNotNil:`, `do:`, `to:do:`, `timesRepeat:`, `keysAndValuesDo:`, `Tasks run:`, `use:`, `waitUntil:then:`, `at:ifAbsent:`, `wait:ifTimedOut:`, `Clock nanosecondsToRun:`) keeps its code in place but has a function's meaning (`checkInlinedBlock`; its locals still belong to the function around it).
  - **`return` leaves the nearest block or message.** In a loop send's block a bare `return;` ends that run of the block (like `continue`), and `return x;` is `sema.unexpectedReturnValue`. In a block that gives the send's value (`ifNil:ifNotNil:` used as a value, `Tasks run:`, `use:`, `at:ifAbsent:` …) `return x;` gives it. The ifFailed clause and statement bodies (`if`, `for`, `case`) aren't blocks: a `return` there leaves whatever block or message they're in.
  - **A block answers only through `return`.** There's no last-expression rule: a block that must give a value and can reach its end is `sema.missingBlockValue`, with a fix-it to `return …;` when it ends in an expression. A send whose value is used wants one from each of its blocks even when the type is inferred (`x := o ifNil: { a } ifNotNil: { [v] v }` gets two fix-its). An inferred block's result is the common type of its returns' values (`void` with none); `return x;` is checked against the type the code around wants (`blockHint`), so `{ return nil; }` where an optional is wanted gives it. Running a block with no result answers the block itself (D16, "Sends with no result").
  - **E2:** a block whose only statement just works out a value (a literal, a name, a field read or a built-in operator on those, `hasNoEffect`) is `sema.blockWithoutEffect`. Where the block's result is inferred the fix-it writes `return …;`, and checking goes on as if it had.
  - **`break` and `continue` can't leave a block** (`sema.jumpLeavesBlock`); a loop inside the block is fine. In a statement-level loop send's block the fix-it rewrites the send as a `for` statement: `a to: b do: { [i] … }` → `for i in a to: b { … }`, `xs do: { [x: T] … }` → `for x: T in xs { … }` (arrays, sets, string views, enums), `n timesRepeat: { … }` → `for _ in 1 to: n { … }`. There's no fix-it when the block also has a `return` (in a `for` body it would leave the message) or for dictionary `do:`/`keysDo:`/`keysAndValuesDo:`.
  - **Option B:** a `return` in a block of a statement-level `ifNil:`/`ifNotNil:` (or two-block form) is `sema.returnInNilBlock`: it would end only the block, which reads as leaving the message. The fix-it writes `if x = nil { … }` / `if x <> nil { … } else { … }`, renaming an `ifNotNil:` block's parameter to `x` (which narrows), so `x` must be a local or parameter that can narrow; the fix-it waits until the whole send is checked, so every use of the parameter is known. On a field there's no fix-it.
  - **`fail` can't leave a block** (`sema.failInBlock`), inlined or not; a failing send inside an inlined block still reaches the message's `error` section or its caller, as before.
  - A `for` over a `do:` (D19) inside an inlined block returns through its loop to that block (`InlinedKind::forBody` markers; `noteForDoReturn` stops at the first real block).
  - A block's `return` doesn't count as leaving the message for `alwaysReturns` (`sema.missingReturn`) or flow narrowing; escape analysis gives its value the send's value effect (`inlinedReturns_`).
  - **Codegen** (`emitInlinedBlock`): the block gets an end block and, when it gives a value, a slot. `return` stores its owned value, leaves the scopes, task groups and locks the block opened (running their defers), releases the block's pending temporaries and branches to the end (`emitInlinedLeave`). A loop send's block is wrapped the same way inside the loop (`emitLoopBody`), so its end goes on to the next element.
- **`return`** (design §5.5, 2026-11-30) leaves the function it's in: the message body, or the nearest block, inlined or not, like a C++ lambda. Nothing ever unwinds the stack.
  - With a known block type, `return x;` must be assignable to its result (`sema.typeMismatch`). A bare `return;` is only for a block with no result (`sema.missingReturnValue`). A value in a block with no result is `sema.unexpectedReturnValue`, and the message says the `return` leaves the block, not the message.
  - Mixing `return;` with `return x;` in an inferred block is `sema.missingReturnValue`.
  - Codegen: a block function's `return` converts the value to the block's result type, releases the block function's temporaries and locals, and leaves any task group or lock opened in it. An end that every path has already returned from is `unreachable`.
  - `return` in a compile-time block or a field initializer is `sema.returnOutsideMessage`.
- **Code generation.** A non-inlined block becomes an internal function `bob.<program>.<message>.blockN(env, args…)`, and calling a block value is an indirect call. An environment is `{class*, refCount, flags, captures…}`: each capture is the variable's address (in its box, for a boxed variable) or, for a copied capture, the value. A heap closure's class releases its captures when it's destroyed. `bobc --explain-dispatch` lists every send and block with how it was compiled, including whether a block's environment is on the stack or a heap closure, and why.

## Classes, protocols and ARC (phase 4)
**Declaring**
- `class Name [inherits Base] [implements P, Q] { public { … } readable { … } private { … } msg … }`.
- Messages without `@[static]` are instance messages, where `self` is the receiver. `@[static]` messages are class-side (`Point origin`), where `self` is the class they're sent to; see "Class-side messages".
- `extends Name [implements P] { msg … }` adds messages and conformances to a class in the same unit, exactly as if declared in the class. For other types, see Extensions.
- A concrete class can be subclassed only in its own module (design §5.4).

**Private messages** (design §4.3): a `msg` in the `private { }` section.
- **Instance messages** follow the rule for private fields (P27-01, `canSendPrivate`): code of the class that declares one, its same-unit extensions included, can send it to any instance (`other key`). A subclass can send it only to `self` or `super`. Anything else is `sema.privateMessage`.
  - A class that overrides a private message declares it too, so it can send it to its own instances. The class it overrides can send it to all of them.
  - An instance of a `@[shareable]` class is sent its private messages only through `self`, because another task may be inside any other one.
- **Class-side (`@[static]`):** they can be sent only from code of the class or a subclass.
- **Overriding:**
  - An override must keep the visibility, in either direction (`sema.overrideMismatch`).
  - Its types must be the same as the message it overrides. Block types are the same when their parameters, result and `@[noalloc]` are (`sameType`), which also goes for implementing a protocol's message.
  - A private message dispatches like any other: `self step: n` in a base message reaches a subclass's private override through the vtable.
- **Not allowed:**
  - meeting a protocol requirement (`sema.privateMessage`);
  - `@[private]` written in source (`sema.invalidAttribute`): the section is the only way to declare one.
- **Interfaces:** an exported class's private messages are written marked `@[private]`, so importers keep the same vtable layout but can't send them.
- **Reflection:** `c messages` doesn't list them, and `perform:` reports `sema.unknownMessage`.

**`@[override]`** (P24-02, D14; proposals-classes §1.2)
- **Required** on a message of a class or protocol that replaces, with the same types:
  - a message it inherits from a superclass, private and class-side ones too;
  - the getter or setter of a superclass's public field;
  - a protocol's default, its own class's protocols' or a superclass's. A protocol that redeclares a default of one it refines needs it too.
- Without it: `sema.missingOverride`. The fix-it puts it in its canonical place in the attributes.
- **Nothing to override** is `sema.nothingToOverride`: no such message above, a class-side message with other types than the inherited one, a protocol message that's only required, a message the superclass has without a body, an extension to another type, a unit's own message, `init`, `destroy` and `copy`.
- A message whose types don't match the one it would replace is only `sema.overrideMismatch`, and an unknown superclass is only that error.
- A superclass's implementation of a required message is an ordinary message: replacing it is an override.
- `extends` of a class in the same unit is part of the class, so the same rules hold there.
- **Interfaces** write it. Importers don't check it, as the module's own compile did.

**Class-side messages** (P24-01; proposals-classes §1.3)
- **They're inherited.** `Dog named: "Rex"` finds `Animal`'s `named:`. `super named: n` in a class-side message sends the superclass's.
- **`self` is the class the message was sent to**, not the one it's written in. In `Animal`'s `named:`, sent to `Dog`:
  - `self kind` reaches `Dog`'s `kind`;
  - `self class` is `Dog`;
  - `self name: n` constructs a `Dog`, with `Dog`'s own field defaults and `init`. Only `Animal`'s fields can be given.
- **`self name: n` with fields' names is always the constructor of `Animal`'s fields**, when `Animal` has no message `name:`. A class-side `name:` that a subclass declares doesn't change it.
- **`-> Self`** (or `-> Self?`) is the result type "the class it was sent to": `Dog named: "Rex"` is a `Dog`, though `Animal` declares `named:`.
  - The value has to come from `self` or `super`: `return self name: n;`, or a send to them that answers `Self`. A plain `Animal` is `sema.typeMismatch`, since `Animal` isn't what `Dog named:` promises.
  - `Self` is only for the result of a class-side message (`sema.invalidSelf`). It can't be a parameter, a part of another type, or an instance message's result.
  - An `@[async]` send to `self` gives a `Task` of the class it's written in, so its result can't be returned as `Self`.
- **Required fields.** If `Dog` has a required field that `named:` doesn't give, `Dog named:` is `sema.missingConstructorArgument`, and names the field. It's an error only where `Dog named:` is sent. `Dog` can declare its own `named:` to fix it.
- **The generated constructor comes last (rule 1.3a).** If `Animal` declares `@[static] msg name:`, `Dog name:` is that message and not the constructor generated for `Dog`'s field.
- **Overriding.** With the same parameter and result types, a message overrides the inherited one, as an instance message does: same visibility, same `@[async]`, its `@[noalloc]`, `@[fails:]` and contracts apply.
- **Replacing.** With other types, it replaces the inherited message for its class and those below. Factories need this: `Brush holding: (h: HBRUSH) -> Brush` below `Handle holding: (h: HGDIOBJ) -> Handle`. It's `sema.overrideMismatch` if a message sends that selector to `self` where `self` can be the replacing class, since the send would reach a message with other types.
- **Not inherited:** C functions, `@[interrupt]` handlers, a unit's own messages, and class-side messages that another module's extension adds. They have no `self` class. A send to `self` reaches the class's own, never a subclass's.
- **Checks count every class `self` can be:** failures, `@[noalloc]`, what keeps its arguments, and what an interrupt handler may do.
- **Where the object goes:** `self name: n` in a class with subclasses makes an object whose size isn't known there, so it's on the heap (`@[stack]` is `sema.invalidAttribute`).
- **C callbacks:** a block that uses `self` captures it when the class has subclasses, so it can't become a `cFunction` (`sema.cFunctionCaptures`). Without subclasses `self` is known, and it can.
- **Code generation.**
  - Each message is compiled once. The class is a hidden first argument, passed even where nothing reads it, so importers needn't know.
  - A send is a direct call. A send to `self` or to a class value that a subclass overrides goes through the class table (`BobClass.classTable`; `SendKind::classVtableCall`, `class table` in `--explain-dispatch`).
  - The table holds the functions that initialize a new object's fields and run its `init`s, then a slot per class-side message, null when nothing overrides it. A class with neither a superclass nor a subclass has none.
- **Interfaces** write `-> Self`, and `@[unbuildable: "named: breed, age"]` on a class with messages that can't build it.

**Abstract messages** (P27-03; proposals-classes §1.9)
```bob
class Shape {
    public { name: string; }
    msg area -> real64;
    msg grow: (by: real64) { pre { check that: by > 0.0; } }
    msg twice -> real64 { return self area * 2.0; }
}
class Circle inherits Shape { msg area -> real64 { return 3.0; } msg grow: (by: real64) { } }
```
- **An instance message without a body is abstract.** Sends to it are checked as usual and go through the vtable. A body with only `pre` and `post` counts as none, as in a protocol, and every message that defines it runs the contract.
- **A class is abstract** when it declares or inherits an abstract message that nothing defines (`ClassInfo::isAbstract`, `abstractMessages`). Nothing marks the class. A subclass that leaves one out is abstract too.
- **No object is of exactly an abstract class.** `s: Shape;`, its constructors, `Shape class new`, and a class-side message that constructs one (`Shape titled: "a"`) are `sema.abstractClass`, which names the messages. `Circle titled: "a"` is fine. A field of type `Shape` has no default, so it has to be given.
- **Defining one** takes no `@[override]`, since there's nothing to replace (`sema.nothingToOverride`). The signature, visibility and `@[async]` must match, as for any override. `super` to it is an error.
- **A public or readable field defines it** with its accessor, by the rule for protocols: the same type, no contract, can't fail. Otherwise it's `sema.overrideMismatch`. `msg v := (n: T);` takes a public field.
- **Taking a body away:** a subclass can declare an inherited message again without a body, or do so with a protocol's default. That replaces something, so it needs `@[override]`.
- **Protocols:** an abstract class still has to declare every message its protocols require, without a body if it leaves it to subclasses (`sema.missingRequiredMessage`). An inherited abstract message comes before a protocol's default, as any inherited message does.
- **Class values:** a `Class of: Shape` only holds classes that can be constructed, so what it's sent always works. An abstract class's name used as a value is a plain `Class`: `(c class) isKindOf: Shape` works, `k: Class of: Shape := Shape` is `sema.typeMismatch`. In its class-side messages `self` is still a `Class of: Shape`, so one that uses `self` as a value can't be sent to `Shape` itself (`sema.abstractClass`).
- **`case` and `supports:`** don't count abstract classes: with every subclass covered, no entry for `Shape` is needed.
- **Analyses:** what a send can fail with, allocate or keep comes from the messages that define it. `@[noalloc]` and `@[fails:]` on the abstract message bind them.
- **Needs a body** (`sema.missingBody`): class-side, `@[interrupt]`, `@[deferred]` and `@[compiletime]` messages, `init` and `destroy`.
- **Reflection:** an abstract class has no `new`. `respondsTo:` and the list of messages leave its abstract messages out; `perform:` runs the one the object's class defines.
- **Interfaces** write `@[abstract]` on the message, which source can't (`sema.invalidAttribute`). In `@[unbuildable:]`, a selector without fields is one that an abstract class can't be sent.

**Class values** (P24-04; proposals-classes §1.3)
```bob
cls := Dog;                      # a Class of: Dog
kind: Class of: Animal := cls;
a := kind named: "Rex";          # a Dog, typed Animal
b := kind name: "Bo";            # constructor messages too
```
- **A class's name used as a value** is the class itself, typed `Class of: C`: assigned, passed, returned, compared, or an element. As the receiver of a message it's what it was, so `Dog named:` is still a direct call. In a class-side message `self` is one too. `obj class`, `Dog class` and a class-side send with no result (D16) have the same type.
- **`Class of: C`** is C or any class below it. It converts to `Class of:` a superclass and to `Class`, never back (`sema.typeMismatch`). Classes with no such relation have the closest common superclass in a list or an `if`, and `Class` when there's none: `[Dog, Cat]` is an `array of: [Class of: Animal]`.
- It's a plain pointer without a default, like `Class` (see "Reflection").
- **C** is a class. A protocol has no class object, and `File` and `Library` are built in, so those are `sema.expectedType`; the class of a `File` is a plain `Class`.
- **Sends.** `kind msg` does what the class it holds would do with it, so `kind hello`, `(a class) hello` and `Dog hello` agree when `kind` holds `Dog`:
  1. C's class-side messages, own or inherited, then its constructor messages. `-> Self` gives a C.
  2. Otherwise what every `Class` understands (`name`, `superclass`, `isKindOf:`, `new` …). So a class-side `name` in C comes before the class's own name; a plain `Class` always gives the latter.
- **What it refuses.** The message must work for every class the value can hold, and the error names one for which it doesn't:
  - a constructor or a message that can't give a field some subclass requires (`sema.missingConstructorArgument`);
  - a message that some subclass replaces with other types (`sema.overrideMismatch`);
  - C functions, and class-side messages from another module's extension, because subclasses don't inherit those (`sema.unknownMessage`).
- **Failures, `@[noalloc]`, escapes and interrupts** count every override below C.
- **Code.** A send is a direct call unless a class below C overrides the message; then it goes through the class table (`SendKind::classVtableCall`). Constructing through a value uses the table's `fields` and `inits` when C has subclasses, on the heap.
- **Compile time:** compile-time code can use class values, but a constant can't hold one (`sema.notEmbeddable`).
- **Model:** `TypeKind::classObject` with `inner` C (`isClassValue`), and `SemanticModel::classValues` for each name used as a value.

**Private subclasses in interfaces** (P24-04)
A module's interface doesn't show the subclasses in its implementation section, but objects and class values it hands out can be of them. So the interface says, on the class they inherit from:
- `@[subclassed: "speak legs;hello"]`: it has such subclasses, and they override these instance messages (and accessors), then after the `;` these class-side ones. Importers send them through the tables. Before this, an importer called the superclass's message directly, and laid out the vtable without the accessors only a private subclass overrides.
- `@[unsendable: "named: Dog breed;odd: Cat;* Dog breed"]`: what a `Class of:` it refuses. Each entry has the selector (`*` for the constructor messages), the subclass, and the fields missing (none: it replaces the message with other types).
- A message's `@[keeps:]` and `@[holds:]` include what their overrides keep and store.

**Open classes** (P28-01, P28-02; D15)
`@[open] class View { @[open] msg draw: (c: Canvas) { … } }`: other modules may inherit the class, and override its open messages.
- **Where.** On a class in an `interface` section, and on its messages: instance, class-side, private or abstract. `sema.invalidOpen` elsewhere:
  - a class other modules can't see, and a protocol or its messages, which any module can implement;
  - a message of a class that isn't open;
  - `init`, `destroy` and `copy`, since every class's own runs;
  - C functions, interrupt handlers, `@[compiletime]` and `@[deferred]` messages.
- **Open without saying so** (`MessageInfo::isOpen`): in an open class, an abstract message (inherited ones too, or no other module could define it), and an override of an open message. In a class that isn't open, an override isn't open either.
- **An open class can always have subclasses nobody here sees** (`ClassInfo::openBelow`: the open class at or below this one), so on a receiver of its type:
  - an open message, and `copy`, goes through the vtable or the class table, even with no override in sight. `--explain-dispatch` says "@[open], so another module may override it". Other messages stay direct calls, and so do open ones sent to a class below it that isn't open;
  - a `case` needs an entry for the class itself, or an `else`;
  - a constructor message can't be sent to a `Class of: View` (`sema.missingConstructorArgument`), since the class it holds may have more fields to give. A class-side message that constructs can.
- **Failures.** An open message fails only with what its `@[fails:]` declares, and without one it can't fail (`sema.declaredFailure`). Its overrides in the module are held to the same.
- **`@[noalloc]`.** Sending an open message counts as allocating unless it's declared `@[noalloc]` (`sema.noalloc.unknownTarget`).
- **What it keeps.** An open message is assumed to keep its receiver and arguments (`mayRunUnseen`), so objects and blocks passed to it, and objects it's sent to, go on the heap.
- **Interfaces** write `@[open]` on the class and on every message that's open.
- **Inheriting one from another module** (P28-02) works as inside the module: fields, `init`, `destroy`, `copy`, class-side messages, class values, protocols, contracts, `@[async]` messages, and private fields and messages on `self`. The subclass can be `@[open]` itself, for a third module. What differs:
  - **Only open messages can be overridden** (`sema.closedMessage` otherwise): not a message that isn't open, private ones included, not a protocol's default the class took over without redeclaring it `@[open]`, and not the accessor of a public field. A subclass's own new message needs another name, because the module calls its own directly.
  - **An override fails with what the open message declares,** or not at all (`sema.declaredFailure`), and is `@[noalloc]` when it is.
  - **A class-side override has the same types** as the one it overrides (`sema.overrideMismatch`), because the module can send it to a `Class of: View`. Inside a module, one with other types replaces it.
  - **Every class-side message the subclass doesn't override must be able to build it** (`sema.missingConstructorArgument`, on the subclass). `@[static] msg titled: … -> Self { return self title: t; }` can't give a subclass's new required field, and the module may send it to that subclass. Private messages don't count. The interface says what a message does with the class it's sent to: `@[receiver: "builds title log;sends kind;value"]` (it constructs with those fields, sends `self` that message, uses `self` as a value).
  - **Contracts.** A module compiles the contracts of open messages, and of the messages they override, for other modules to run (see "Contracts", "Across modules").
- **From a bob DLL** it's the same. A class object can't hold the address of a superclass in another DLL as a constant, so it starts without one. The image lists such classes in the section `.bobsup$m` (`__DATA,__bobsup` on macOS), and its entry sets them (`bobLinkClasses`), and what they inherit, before it registers its classes. A later version of the DLL can add overrides; see "New versions" under "bob DLLs".

**Creating**
There's no `new` (design §4.3a).
- `p: Point;` constructs a `Point` with every field defaulted. This is the only form that builds a default object; there's no expression for it.
- `Point x: 4 y: 7` is a **constructor message** generated from the class's **public** fields, including inherited ones:
  - Pass any of them, in declaration order (`sema.constructorOrder` otherwise). Private fields can't be passed.
  - A user-declared `@[static]` message with the same selector takes precedence, an inherited one too.
  - `x := Point new` is `sema.unknownMessage`, with an explanation.
- **Order of construction:**
  1. Allocate a zero-filled object.
  2. Store the fields that were passed.
  3. Run the initializers of the other fields, superclass fields first. A field with no initializer gets its type's default: 0, the first enum member, the low bound of a subrange, nil, an empty string or container, or, for a non-optional class field, a **default-constructed** object of that class.
  4. Send each class's `init`, superclass first.
- **Required fields.** A non-optional class field with no initializer is *required* when its class can't be default-constructed: it's a protocol, it has required fields itself, or it would contain itself (`next: Node`). A fixed array or tuple field that holds something without a default is required too (`array of: Car by: [0 to: 3]`, `tuple [Car, int32]`; see "First value"), and so is a `Task`, `TaskPool` or `Semaphore` field.
  - A constructor message must pass every required field (`sema.missingConstructorArgument`).
  - `x: C;` is `sema.uninitializedReference` when C has required fields, and the error shows the constructor to write.
  - A *private* required field is an error at its declaration, because nothing outside the class could set it.
- **`msg init { … }`** takes no arguments and returns nothing (`sema.invalidInit` otherwise, also for `init:` selectors). It runs automatically for each class that declares one, superclass first. It sees every field and can set private ones. It isn't a message you can send.
- **`msg destroy { … }`** (phase 18, proposals-classes §1.5) runs when the object goes away: the last strong reference goes, or, for a stack object, its variable's scope ends.
  - No arguments, no result, an instance message, not `@[static]` or `@[async]`, and not in a protocol (`sema.invalidDestroy`), at most one per class (`sema.redeclared`), and not added by an extension to another type (`sema.cannotExtend`; a same-unit `extends` of the class is part of the class).
  - Each class's own `destroy` runs, subclass first, while every field is still set; then the fields are released (each class's `destroy` doesn't need to call `super`).
  - It can't be sent (`sema.destroyNotSendable`) and isn't listed or reachable by reflection. To release early, give the class its own message (`close`) and have `destroy` skip what's already released.
  - It can't fail out (`sema.entryCantFail`); a failing send in it needs `ifFailed { }` or its own `error` section (`sema.unhandledFailure` otherwise).
  - It can't keep `self` (`sema.destroyKeepsSelf`): storing it, returning it or passing it to something that keeps it. Inside it, weak references to the object already read nil.
  - A class whose chain has a `destroy` has no generated `copy`: `a copy` is `sema.noCopy` (declare a `copy` that makes a real duplicate). Reached through a base class without one, the generated copy traps (`copied an object whose class has a 'destroy'`, exit 101).
  - Interfaces carry it, so a module's class keeps its rules in importers; the module's generated destroy function runs it. `File` closes its handle the same way, in its built-in destroy.
- **`copy`** is generated for every class that doesn't declare its own:
  - It makes a new object of the receiver's dynamic class with the same field values. References and strings are shared and retained, not deep-copied.
  - It then runs `init` again.
  - It has a vtable slot, so `(a: Animal) copy` copies a `Bird`.
  - On a `@[shareable]` class it needs every field to be shareable (see Concurrency).
- Construction that can fail, or that returns an existing object, is an ordinary `@[static]` message.

**Where objects live** (`bobc --explain-dispatch` reports each allocation)
- An object created by `x: C;` or `x := C f: …` goes **on the stack** when it provably doesn't outlive the function that creates it:
  - Nothing it's assigned to escapes. Escaping means it's stored into a field or container, returned, passed to a block, used as a key, captured by a heap closure, held by a weak or unowned variable, or passed to a message that keeps that parameter or `self`.
  - Each message's summary of what it keeps is computed over the whole program, to a fixed point, so recursion is handled. Vtable and protocol sends use every implementation that could run. A protocol that is imported, or in this unit's interface, can have implementers this unit can't see, so a send through it counts as keeping its receiver and arguments; private subclasses are covered by the interface ("Private subclasses in interfaces").
  - No `init` in the class chain keeps `self`.
  - Every variable it's assigned to is declared in the same function and the same loop body, in its variable's scope or one inside it. That lets the end of the scope destroy it, and the next pass of a loop reuse the memory, safely.
  - The object is at most 4 KB (larger ones need `@[stack]`).
- Everything else goes on the heap, including `copy` and other message results, which are built inside the message.
- **No reference counting on stack objects.** A local whose every assignment is a stack object, nil, or another such local (`SemanticModel::stackOnlyLocals`) gets no retain or release calls at all: not on stores, loads, `ifNotNil:` bindings or function exit. A stack object reached some other way (as `self` inside its own messages, or through a parameter) still sees the ordinary calls, but it carries the immortal flag, so they return at once. It never appears in the leak report. It's destroyed (its `destroy` runs and its fields are released) when its variable's scope ends, or when a loop runs its declaration again.
- `@[stack] x := C f: …;` *requires* stack placement: if the object escapes, it's `sema.stackEscape` at the point where it escapes, with the reason. `@[heap]` keeps it on the heap.
- Both attributes apply only to declarations that create an object (`sema.invalidAttribute` otherwise). Records and other values already live in the variable.

**Fields**
- Inside the class (and its subclasses), its own object's fields are reached by bare name (`count := count + 1`) or as `self.count`.
- **On another object, `.` reaches only fields the current class itself declares** (P27-01): `other.x` in `Point`. In a subclass of `Point` it's `sema.privateField`, for a public `x` too; that one is read and set with its accessor, `other x`. A subclass has inherited private fields only on `self`.
  - So a subclass's factory (`made: Brush; made.address := n;`) can't fill in a private field it inherits. The class that declares the field gives it a private class-side message: `@[static] msg fill: (made: Handle) with: (n: int32) { made.address := n; }`, sent as `self fill: made with: n`. The COM classes `bobimport` writes do this.
- Outside, `.` is `sema.privateField`. Public fields get synthesized accessors instead (`p x`, `p x := 5`), compiled to inline loads and stores. A message the class itself declares with the same selector replaces the accessor.
- **Accessors are messages, and a subclass can override them** (P24-03): with `public { name: string; }` in `Animal` and `msg name -> string` in `Dog`, a `Dog` answers its own message however it's held. `super name` in `Dog` reads the field, and a setter is overridden the same way (`msg name := (n: string)`).
  - **Cost:** an accessor nothing overrides stays a load or store. An overridden one gets a function and a vtable slot in the field's class (`addOverriddenAccessors`), and only sends that could reach the subclass go through it. Importers work out the same slots from the interface, which doesn't list them.
  - **Rules:** the usual ones for overrides, or `sema.overrideMismatch`: the field's exact type, public, not `@[async]`. It also can't fail, since senders of an accessor handle no failure.
  - **`@[atomic]` fields:** their accessors can't be overridden (`sema.overrideMismatch`), because `a hits incr` works on the field itself.
  - **Inside a message,** the bare name and `other.name` are the field; `self name` and `other name` are messages. Changes through an accessor (`a legs incr`) use the overriding getter or setter.
  - **Private fields** have no accessor to override: a subclass may use the name for an unrelated message.
  - **Protocol defaults:** a public field's accessor, own or inherited, comes before a default of the same selector. If it can't stand in for it (another type, a contract), that's `sema.overrideMismatch`, and the class must define the message.

**Readable fields** (P27-02, D12): `readable { count: int64; }` declares fields anyone can read and only the class can change.
- **Reading** is as for a public field: the accessor `c count`, which a subclass can override and which can meet a protocol's requirement, `get:of:`, and the constructor message, which can pass it (`Counter count: 3`).
- **Changing** one follows the rule for private fields (`canSetField`): code of the class on any instance, a subclass on `self`. That goes for assigning it, `incr`, `add:` and the like on a container, a part of a record (`spot.x := 1`), and `@[atomic]` updates.
  - Anything else is `sema.readOnlyField`, or `sema.notAssignable` where the change goes through the accessor (`c items add: 3`, `c count incr`).
  - An extension of an imported class reaches the field by its bare name, but only to read it.
- **An object in a readable field** can still be sent messages that change it. Only the field is fixed, not what it refers to.
- **There's no generated setter**, so none to override and none for a protocol that requires one. The class or a subclass can declare its own, `msg count := (n: int64)`, which is then an ordinary public message.
- **Reflection:** `set:of:to:` is `sema.readOnlyField` when the class and name are known, otherwise a `reflection mismatch` trap (`BobFieldEntry::readOnly`).
- **`@[mutex]` and `@[spinLock]`** fields can't be readable (`sema.invalidAttribute`): reading one means `use:`, which lets the block change it.
- **`@[shareable]` classes:** as for a public field, the type must be shareable, and reading takes a turn.
- **Model:** `FieldInfo::isPublic` is true and `onlyReadable` too. Interfaces write the section.

**Setters** (phase 15)
- `r count := v` sends `r` the setter `count:=`. `r` is evaluated once, then `v`. The send answers nothing, so it's a statement.
- **Lookup** is the ordinary one: a message `count:=` (declared, inherited, from a protocol or an extension) wins. Otherwise a public field `count` gives the generated setter, a store. Visibility, overrides, `@[shareable]` (`sema.readOnlyField` from outside) and `@[atomic]` fields work as for any send or store.
- **Custom setters:** `msg count := (n: int64) { … }` replaces the generated one. Inside it, `count := n` is the field store, as anywhere in the class. A setter with no field behind it is a computed property (`msg fahrenheit := (f: int64) { celsius := … }`).
- **Rules** (`sema.invalidSetter`): one parameter (the grammar), no result, an instance message, not `@[async]`, `@[deferred]` or `@[interrupt]`. An extension may add a setter to a class or to a value type. On a value it's always `@[mutating]`, without the attribute (see [Messages that change a value](#messages-that-change-a-value-mutating-phase-23)); a record's own field name can't be one (`sema.extensionClash`), since `r.x := v` sets it.
- **Protocols** can require setters (`msg frame := (r: Rect);`). A public field satisfies a protocol's required getter `frame -> T` or setter `frame := (v: T)` when its type is exactly `T`, the requirement has no `pre`/`post` and can't fail, and the field isn't `@[mutex]` or `@[spinLock]`. The class then gets a generated accessor message (`MessageInfo::accessorField`), whose function is the field's load or store, for the witness table and for vtable and direct sends. Accessors aren't written to interfaces: an importer makes the same one. A field of the wrong type leaves the requirement missing (`sema.missingRequiredMessage`).
- **The old form** `r count: v`, where `count:` names no message but `count:=` or a public field exists, is `sema.setterSyntax`. Its fix-it replaces `count:` with `count :=` (`bobc --fix` applies it). It's then checked as the setter, so no other errors follow from it. With the setters gone from keyword selectors, `count:` is an ordinary keyword message, which an extension may add.
- **Symbols:** a setter's function is `bob.<unit>.<Class>.count:set`, because `=` in a COFF export directive would read as an alias.
- **Reflection** lists custom setters as `count:=` and `perform: "count:="` sends them. Generated accessors aren't listed; fields are listed as fields.

**`nil` and optionals**
- A non-optional class reference is never `nil`. A local or field declared without a value is default-constructed (see **Creating**), or it's `sema.uninitializedReference` when that isn't possible. A protocol-typed local needs a value (`sema.newProtocol`).
- `Name?` may be `nil`.
- `x = nil` and `x <> nil` test it.
- `x ifNotNil: { [value] … }`, `ifNil:`, `ifNil:ifNotNil:` and `ifNotNil:ifNil:` unwrap it, inlined.
- Sending other messages to an optional is `sema.optionalReceiver`.
- Any other type can be optional too (see **Optionals**).

**Equality and records**
- `=` and `<>` on references compare identity, always. Declaring either in a class, a protocol, an extension of a class or on the program is `sema.reservedSelector` (P25-03): it would never be sent. For equality by value, declare a keyword message such as `sameAs:`.
- Records can't hold references (`sema.referenceInRecord`), since records are strictly data.

**Protocols**
- `@[protocol] class P { msg area -> int32; msg describe -> int32 { … } }` declares required messages (no body) and defaults (body).
- No fields, no `new`, no class-side messages.
- `@[protocol] class Q inherits P` refines P.
- A conforming class must define every required message with exactly the declared signature (`sema.missingRequiredMessage`, `sema.overrideMismatch`). Defaults it doesn't define are adopted.
- When two protocols both supply a default for one selector, a refining protocol's default wins over the one it refines. Two unrelated defaults clash (`sema.conflictingDefaults`, even with the same signature), and the class must define the message itself to choose. Before P14-08 the class silently adopted whichever came first, and its witness slot for the other protocol could hold a function of the wrong type.
- Overrides in subclasses must also keep the signature.

**Dispatch** (`--explain-dispatch` shows it per send)
| Receiver's static type | Selector | Compiled to |
|---|---|---|
| class `C` | one implementation in `C` and everything below it | **tier 1**: direct call |
| class `C` of a bob DLL | any | **tier 1v**: call the function the DLL exports for the message, which looks it up ("New versions of a bob DLL") |
| class `C` | overridden somewhere below `C` | **tier 1v**: load `isa`, call through vtable slot |
| protocol `P` | any | **tier 2**: itable. Load `isa`, find the class's witness table for `P` (`bobWitness`), call through the message's slot |
| `super` | any | direct call to the superclass's implementation; one inherited from another DLL is read from the superclass's slot |

- Instance messages compile to `bob.<unit>.<Class>.<selector>(self, args…)`, class-side ones to `bob.<unit>.<Class>.class.<selector>`. Protocol defaults compile to `bob.<unit>.<Protocol>.<selector>`; their sends to `self` go through the itable.
- The method table (`{selector, implementation}`, for `bob_msgSend` and reflection) depends on the class's reflection level (see **Reflection**). At `invoke` each entry points at a thunk, `….msgSend(self, selector, args…)`, which drops the selector and tail-calls the message. `perform:` calls the same thunks. At `identity` and `introspect` the entries have no implementation, and at `none` the table is empty.
- Every class gets a vtable slot for each of its instance messages, with inherited slots first.
- **Itables (phase 8).** A protocol's slots are the messages of the protocols it refines first (in the order it names them, without repeats), then its own, in declaration order. Every class has a witness table for each protocol it conforms to, directly, by refinement or through a superclass, filled with its own implementation, an inherited one or the protocol default. A value of a refined protocol can be used as the protocol it refines, because each protocol has its own table. Adding or reordering protocol messages changes the interface, so importers recompile.
- Protocol messages can return records.

**Object layout and runtime**
- An object is `{class*, refCount: uint32, flags: uint32, fields…}`, with inherited fields first and the object allocated from bob's own heap (`platform/common/pageHeap.cpp`).
- The class info (`BobClass` in `src/shared/objectModel.h`) holds the superclass, the name (an immortal string, null below `identity`), instance size, `destroy` function, method table `{selector, implementation}`, the conformance count, the method cache, the conformance list `{protocol, witness table}`, the introspection table (`BobClassMeta`, null below `introspect`) and the identity (`"unit.Class#fingerprint"` for a class of a module or lib, else null) and the class table (see "Class-side messages"), followed by the vtable (at offset 88).
- A protocol descriptor (`BobProtocol`: name and slot count) is emitted link-once by every module that uses the protocol, so its address identifies it program-wide, like a selector. `bobWitness` scans the class's conformance list for it. It only reads immutable tables, so nothing in protocol dispatch is written at run time.
- Selectors are unique strings, compared by address.
- `bob_msgSend` (assembly, one per calling convention) probes a per-class cache and falls back to `bobMsgSendLookup`, which walks the superclass chain. An unknown selector traps, and so does one listed without an implementation (a class below `invoke`). No generated code uses it any more; it stays for reflection (`perform:`).

**Reference counting (ARC)** (atomic counts)
- Variables and fields own one reference. Parameters and `self` are borrowed.
- Message results and `new` are owned (+1).
- An owned value that's only used within a statement (an argument, a receiver, a result that's ignored) is released when the statement ends. A container, or a tuple or optional holding one, is let go sooner: as soon as the send that used it has its answer, unless that answer holds a pointer or slice. So `items at: i put: (items at: j)` finds nobody else holding `items` and changes it in place (`Generator::releaseContainersOf`).
- Assignments retain the new value and release the old one.
- A variable is released when its scope ends (phase 18, "Scope exit" below), by any route out of it. Variables declared in a loop are released at the end of each pass.
- Values loaded from fields, or from variables captured by a block, are retained while in use, because the callee could overwrite their source. Not so the container of a built-in read (`count`, `at:`, `first`, `includes:` …) whose arguments only read and calculate: nothing can change its source meanwhile, so it's read without a reference (`Generator::changesNothing`). The same goes for a string that's only compared (`a < b`, `(xs at: i) = name`): read from a variable, a field or an array element that nothing changes before the comparison, it isn't retained (`Generator::emitCompared`).
- When the count reaches 0, the object is marked destroyed, each class's `msg destroy` runs (subclass first, below), then the generated destroy function releases the object's reference fields and the memory is freed. Once marked, retain and release on it do nothing, so a `destroy` that sends to `self` or holds it in a local can't revive it or destroy it twice.
- **A count that reaches 2^31 stays there** (P33-03): the object is never freed, instead of the count wrapping to 0 while it's still in use. `bobRetain`, or a weak or unowned read, sets the header's immortal flag at the limit, and from then on retain and release do nothing, as for a literal. An array or string like that is copied when it's written to, like any shared one. Its `destroy` never runs, and the leak report counts it. It takes 16 GB of references to one object to get there, or references that leak (a foreign exception through bob's frames). Tests: `tests/referenceCountTests.cpp`, and the Linux runtime's tests.
- Cycles aren't collected; break them with `weak` or `unowned` references (below).
- An `ifNotNil:` binding, a case payload binding and an `ifFailed { }` error are released when their block ends, like any variable of that scope.

**Scope exit** (phase 18, design §6.1)
- A variable's scope is the statement list it's declared in: a message body, a `{ }` group, an `if`/`else` branch, a loop body (each pass), a case entry, the block of an inlined send (`do:`, `ifNotNil:`, `ifFailed { }`, `Tasks run:`, `use:` …), a `defer` body, or a whole `for` loop for its loop variable. Block parameters bound by an inlined send belong to that block's list.
- When the scope is left, by falling off its end, `return`, `fail`, a failure going to the `error` section, `break` or `continue`, its `defer`s run (below), then its variables are released and its stack objects destroyed, in reverse order of declaration. Leaving several scopes at once does this for each, innermost first, and leaves each `Tasks run:` group (waiting for it) and `use:` lock in between.
- The body's own variables go when it's left, before the `error` section or `post` runs (neither can see them).
- A value a scope produces (an inlined block's `return` value, the ifFailed clause's value, a returned value) is taken (+1) before the scope's variables go.
- Captured variables: a closure that copies a variable keeps its own reference, so the variable still goes at the end of its scope. One shared with heap closures lives in a box: the scope lets go of its box (getting a fresh one if the scope runs again), and the value lives as long as the closures. Only a variable that a block on the stack reads in place (`SemanticModel::stackCapturedLocals`) lives until the message returns, since the block may still be called; such variables then go in reverse order of declaration.
- A started task lets go of what its block captured as soon as the block returns, before it reports done; so once a `wait` (or the end of `Tasks run:`) returns, nothing a finished task captured is still held by it, and an object whose last reference was a task's copy has been destroyed.
- The value a `use:` binds is moved back into its field when the lock opens, not released.
- A scope's variables are zero once it's cleaned up, so a later exit or the function's own release finds nothing left.

**Weak and unowned references** (phase 8)
- `@[weak]` and `@[unowned]` go on a class field or on a variable's declaration: `@[weak] parent: Node?;`, `@[weak] me := self;`, `@[unowned] owner: Customer;`. Neither keeps its object alive.
- A **weak** reference reads as `nil` once its object is destroyed, so its type must be optional (`sema.invalidOwnership` otherwise). An implicit declaration (`@[weak] me := self;`) gets the optional type `Node?` by itself.
- An **unowned** reference keeps its declared type. Reading it after its object is destroyed traps (`unowned reference to a destroyed object`, exit 101). An unowned class field with no initializer is required, and an unowned variable needs a value, because a default-constructed object would have no owner and be destroyed at once.
- Only object references can be weak or unowned, and in a generic block a blank (Generics). The attribute goes on the declaration, not on a later assignment.
- Reading either gives a strong reference for the rest of the statement, so the object can't vanish while it's in use.
- An object assigned to a weak or unowned variable goes on the heap, because it has to be destroyed when its last strong reference goes, which a stack object never is.
- In the runtime, weak and unowned references count in the upper bits of the header's `flags`. When the strong count reaches 0 the object is destroyed (its fields released), and its memory is kept until the last weak or unowned reference lets go. That count has 24 bits. At 2^23 it stops (P33-11, the header's `bobObjectWeakStuck` flag): the object is still destroyed as usual and weak references to it then read as `nil`, but its memory is never freed. The leak report leaves that memory out, as the program did nothing wrong. The object header also has a stack flag (`bobObjectIsOnStack` in the runtime), set for stack objects and stack environments. `obj isOnStack` reads it.
- Interfaces (`.bobi`) carry `@[weak]` and `@[unowned]` on exported fields.
- **Leak report:** at exit, the runtime prints `bob: leak: N object(s), M bytes still allocated at exit` to stderr if anything is still alive. The test harness requires every program to report nothing, except `leakCycle.bob`, which checks that the report works.

#### Blocks that hold `self`
`sema.blockHoldsSelf` (P33-09, `analyzerKeptBlocks.cpp`) is a warning for a block that uses `self` or one of its fields while `self` holds the block. Neither is ever freed then:
```bob
onPress := { clicks := clicks + 1; };           # warning: the button holds the block, which holds the button
```
- **When `self` holds a block:**
  - it's in a strong field of `self`, directly or through a variable: `onPress := { … };`;
  - it's in a container there: `handlers add: { … };`;
  - it's in an object that `self` holds, because it was given to a constructor message or a public field, or passed to a message that stores it: `okButton onPress: { … };`. That object may be in a field of `self`, in a field of such an object, or in a container (`for b in buttons { b onPress: { … }; }`), and it may be put there after it got the block.
  - it's in another block that `self` holds.
- **What a message stores** in its receiver is worked out like what it keeps, over the whole program to a fixed point (`MessageInfo::paramHeld`), and goes into interfaces as `@[holds: "action"]`. A send that could run several messages counts what any of them stores.
- **No warning:**
  - when the block has only a `@[weak]` or `@[unowned]` variable for `self`, or the field is one;
  - for blocks given to tasks and pools, which let go of them when they've run;
  - when the code that will run can't be seen: an open message, or a protocol from another module or in this unit's interface;
  - for what a message answers: `self button onPress: { … };` isn't seen when `button` is a message with a body.
- **It doesn't look at the order.** A block that's taken out again later (`onPress := nil;`) is reported too: until then it's a cycle, and always one if that code isn't reached.
- **The fix** (`bobc --fix`) gives the block a weak reference, and lets it do nothing once the object has gone:
```bob
@[weak] me := self;
onPress := {
    owner := me;
    if owner = nil { return; }
    owner clicks := owner clicks + 1;
};
```
  There's none when the block answers something, uses `super`, a field of a record field (`size.width`) or `self` inside another stored block, or holds `self` through another variable. Names that are taken get a number: `me2`.
- A generic block is looked at once, where it's written. The check runs only when the unit has no errors.

**Stored blocks and their targets** **[Proposed]** (roadmap P41-06; nothing is built yet, and no API follows it so far)
- A core or library API that keeps a block beyond the call (a timer, an observer, a delegate, `connect: target do:`) takes the block's target separately, holds it weakly, and passes it into the block. So ordinary code doesn't write `@[weak]`, and the target and the block don't keep each other alive.
- The rule arrives with phase 41's timers, the first such API. The newui port's delegates follow it (NB-5).
- Open: its exact wording, and which existing APIs change.

**Reflection** (phase 8, design §9: 8a levels, 8b introspection, 8c invocation)
- Every class has a reflection level: `none`, `identity`, `introspect` or `invoke`. It's `introspect` unless the class says `@[reflect: level]` or the unit header does (`@[reflect: none] program p, …`), which sets the default for the unit's classes. A value that isn't a level is `sema.invalidAttribute`.
- `--reflect-max=level` caps every class the unit compiles. A class that explicitly asked for more is lowered and gets the warning `sema.reflectCapped`. An imported class keeps the level its module was compiled with; the interface writes it on every class (`@[reflect: introspect] class Square …`).
- What each level emits: `none` gives no name and an empty method table. `identity` adds the name and the selectors. `introspect` adds the class's introspection table (`BobClassMeta`): its own public fields (name, type name, type key, offset, size, ownership), its own sendable instance messages with their signatures, and every protocol it conforms to. It also holds the qualified name and the level. `invoke` adds the implementations (the `.msgSend` thunks, in the method table and in the introspection table), the default constructor (only when every field has a default), and an entry in the class registry.
- `obj class` is the object's dynamic class, a `Class of:` its static class (a `Class` when that's a protocol): a plain pointer to the class descriptor, never reference counted. `Button class` names one; a protocol has no class object (`sema.unknownMessage`). Both are tier 0: a load of the object's `isa`, or a constant.
- A `Class` has no default: a local needs a value (`sema.uninitializedReference`), a field without an initializer is required, and it can't be a record field. `Class?` is an ordinary value optional.
- `c name` is a `string`: the class's name, or `""` at `none`. `c superclass` is a `Class?`, nil for a root class.
- `c isKindOf: d` is true when `d` is `c` or one of its superclasses (`bobClassIsKindOf`). `c respondsTo: "sel"` looks the selector up in `c` and its superclasses by text, so a string built at runtime works too (`bobClassRespondsTo`). It's false at `none`.
- Classes compare with `=` and `<>`.
- `c fields` is an `array of: FieldMeta` (`name`, `typeName`, `offset`, `size`), the same class `T meta fields` returns. It lists public fields only, superclass first. Each class contributes what it declares itself, so a superclass below `introspect` contributes nothing. `offset` is from the start of the object (fields begin at 16).
- `c messages` is an `array of: MessageMeta` (`selector`, `argumentTypes: array of: string`, `resultType`, which is `"void"` when nothing is returned). It lists instance messages, inherited ones first, and includes protocol defaults the class adopts. `init`, the generated `copy`, class-side (`@[static]`) messages and compile-time-only messages aren't listed. An override shows up under both the superclass and the subclass.
- `c protocols` is an `array of: string`: every protocol the class conforms to, directly, by refinement or through a superclass.
- All three are empty below `introspect`. They're tier 1 runtime calls (`bobClassFields`, `bobClassMessages`, `bobClassProtocols`) that build fresh arrays from the tables.
- `c get: "name" of: obj` reads a public field. The result type comes from context: the declared variable, the parameter it's passed to, or the other operand. Without one it's `sema.reflectNeedsType`. `obj` must be an object (`sema.typeMismatch`).
  - At runtime (`bobClassFieldOffset`) it traps with `reflection mismatch` unless `obj` is a `c` (or a subclass), the field exists in `c` or a superclass at `introspect` or above, its type matches the result type exactly (no widening; class types match by unit and name), and it is held strongly (weak and unowned fields can't be read this way). A successful read is a load at the found offset plus a retain.
  - When the class is named statically and the field name is a literal (`Rect class get: "w" of: r`), the same checks happen at compile time: `sema.unknownField` (no public field), `sema.reflectLevel` (the declaring class is below `introspect`) and `sema.typeMismatch`. The runtime lookup still runs, because `obj` might not be a `Rect`.
- `c qualifiedName` is `"unit.Class"`: the declaring unit's dotted name, then its namespace path if any (`"io.net.Socket"`), then the class name. It's `""` below `introspect`.
- **Invoke-level operations** need the class at `invoke`, and the program needs a `Reflector`:
  - `msg main: (r: Reflector) -> int32` or `msg main: (args: array) reflector: (r: Reflector) -> int32`. `Reflector` is only allowed as the type of main's parameter (`sema.invalidReflector`). It carries nothing at runtime (null is passed); declaring it is what allows the four operations below.
  - When a program uses any of them, or imports a module whose interface says `reflector: "needed"`, and its main has no Reflector, that's `sema.reflectorRequired`. It's reported at the first such send, or at main when only a module needs it. A module or lib that uses them, or imports one that does, writes `reflector: "needed"` in its interface header.
  - Compile-time code can't use them (`sema.reflectorRequired`).
- `c perform: "sel" on: obj` with zero to three `with:` arguments. The selector's colon count must match the arguments (`sema.blockArity` for a literal). The argument types are the expressions' own types, so an untyped `2` is an `int32`; write `2i64` for an int64 parameter. The result type comes from context. Without one, the message must return nothing.
  - At runtime (`bobClassMethod`) `obj` must be a `c`. The message is searched by text from obj's own class up, so an override runs. Its signature key (`"int64,string>bool"`, with class types qualified by unit) must equal the call's. Its class must be at `invoke`. Each failure traps with `reflection mismatch`. Then the message's `.msgSend` thunk is called as `(obj, null, args…)`.
  - On a class named statically with a literal selector, the message is found at compile time (`sema.unknownMessage`, `sema.reflectLevel` below `invoke`). The arguments then convert to its parameter types and the result is its return type, so `x := Rect class perform: "scale:" on: r with: 2` works.
  - The object and the arguments count as escaping, since the message isn't known.
- `c set: "name" of: obj to: value` writes a public, strongly held field (released old value, retained new). The value's own type must be the field's type exactly. The declaring class must be at `invoke`, checked at runtime by `bobClassFieldOffset` and at compile time on a named class (where the value converts to the field type). The value counts as escaping.
- `c new` makes a default-constructed object (the class's `new` function: field initializers, then `init`). The context gives the type, a class, protocol or optional of one (`sema.reflectNeedsType` otherwise). At runtime (`bobClassNew`) it traps unless `c` is at `invoke`, every field has a default, and the class is (or conforms to) the expected type. On a named class all three are checked at compile time.
- `Class named: "unit.Button"` is a `Class?`. It searches the program-wide registry of `invoke` classes, first by qualified name, then by bare name when exactly one class has it. Ambiguous or unknown names give nil, and so do classes below `invoke`.
  - The registry is built by the linker. Each module puts a pointer to each of its `invoke` classes, including private ones, in the COFF section `.bobcls$m`. The runtime brackets the section with `.bobcls$a` and `.bobcls$z` and skips the zero padding the linker may insert. For Linux the section is `bobcls`, and for macOS `__DATA,__bobcls`; there the linker defines the symbols around it (`platform/classRegistry.h`).
  - A class stays in the registry when nothing else refers to it, generic ones included, so its name always finds it.
- `obj isOnStack` is true when escape analysis put the object in a stack frame (a test of the header's stack flag). Asking doesn't make the object escape.
- `class`, `supports:`, `=`, `<>` and the instance message `isOnStack` are built in; declaring them is `sema.reservedSelector`.

## Enums, subranges and named types (phase 5)
**Enums** (`enum Color { red; green; blue; }`, `enum PciClass : uint8 { storage := 0x01; … }`)
- Storage is `int32` unless given. Values count up from 0 or from the previous explicit value. An explicit value must be an integer literal that fits the storage. Duplicate values are `sema.duplicateEnumValue`.
- Members are always qualified (`Color red`). An enum is its own type with no conversion to or from integers. `=`, `<>`, `<` … compare values of the same enum.
- Stored as the member's **value** (C layout). `ordinal` is the position, and differs from `value` when values are sparse.

| Message | Result |
|---|---|
| `Color red`, `Color first`, `Color last` | compile-time constants |
| `Color count` | `int32` constant |
| `c value` / `c ordinal` | storage integer / `int32` |
| `c succ`, `c pred` | next or previous member; traps past the ends (`no next or previous member`) |
| `c incr`, `c decr` | changes `c` to the next or previous member ([more](#incr-and-decr-p23-02)) |
| `c name`, `c printString` | the member's name (an immortal string, nothing allocated) |
| `Color fromValue: n` | `Color?`: nil when no member has that value |
| `for c in Color { }`, `for c in Color red to: Color blue { }`, `Color do: { [c] }` | loops over members in order |

- A variable of an enum type with no initializer starts as the **first member**, not 0.

**Sets of enums** (`p: set of: Perm := [Perm read, Perm write];`) are bitmasks: bit *n* is the member whose value is *n*. The width is the smallest of 8/16/32/64 bits that holds the largest value, or the storage if that's wider.
- **Values 0 to 63** (P33-13): a set of an enum with a member outside them is `sema.enumSetRange`, wherever the set type is written or inferred. The error names the first such member and its value, and suggests `hashtable keys: Perm values: bool`.
- `+` union, `-` difference, `*` intersection, `=`, `<>`.
- `includes:`, `count` (`int32`), `isEmpty`, and `value` (the raw mask, unsigned).
- `add:`/`remove:` change a variable or field in place.
- `(set of: Perm) fromValue: bits` gives a `set?`, nil when unknown bits are set. The parentheses are the general rule for a type in an expression (§ Generics, "Expressions").
- `for m in p` visits members in ordinal order.

**`case`** over an enum, an enum subrange or an integer subrange may leave out `else` if its labels cover every value. Otherwise it's `sema.caseNotExhaustive`, which names up to five missing members. Labels are members (`Day mon`, also `Day first` and `Day last`), integer literals for an integer subrange, or ranges `(Day mon to: Day fri)`, and must not overlap. An `@[constant]`'s name isn't a label (`sema.caseLabelNotConstant`). A `case` that covers everything counts as returning when every entry returns.

**Subranges** (`type Percent := 0 to: 100;`, `type Port : uint16 := 1 to: 65535;`, `type Weekday := Day mon to: Day fri;`, inline `pct: 0 to: 100`)
- Bounds are integer literals or members of one enum.
- Storage is the smallest of `uint8 … uint64` (or `int8 …` when the low bound is negative) unless given with `: T`.
- **Out is free**: a subrange widens to its base like the base does. Arithmetic and comparisons use the base (`pct + 1` is `uint8`). `x := pct` keeps the subrange.
- **In is checked**. A literal outside the range is a compile error. Any other integer (or member, for enum subranges) is checked at run time and traps with `value out of range`.
- `Percent fromValue: n` gives `Percent?`.
- `Percent first` / `last` / `count`, and `for i in Percent { }`.
- A subrange variable with no initializer starts at the low bound. This includes fields of records and classes.

**Named types** (`type PhysAddr := uint64;`)
- A named numeric, `bool` or `char` type is **distinct**. It has the base's storage and operators, but mixes only with itself: `p + q` is a `PhysAddr`, untyped literals adopt it, and assigning a `uint64` or a `VirtAddr` is `sema.typeMismatch`.
- `p value` gives the base, and `PhysAddr fromValue: n` makes one. An error about mixed numbers suggests whichever is needed, with a conversion first where the base needs one (`PhysAddr fromValue: n asUInt64`).
- `@[alias] type Handle := uint64;` is just another name for `uint64`.
- A named block type is always an alias (see [Blocks](#blocks-phase-3-escaping-in-phase-8)).
- Distinct record and class types aren't supported yet.

## Payload enums (phase 13, proposals.md §3)
`enum Token { number: int64; word: Span; open; }`: a member may carry one payload, which makes the enum a tagged union (type kind `payloadEnum`), not an ordinal type.
- **Construction:** `Token number: 42` (the argument converts to the payload type, so untyped literals adopt it) and `Token open`. `Token number` without its payload is `sema.missingPayload`; `Token open: 3` is `sema.unexpectedPayload`.
- **Not ordinal:** members can't have values (`sema.payloadEnumValue`), and `first`, `last`, `fromValue:`, `value`, `ordinal`, `succ`, `pred`, `for … in`, and subranges of it are `sema.notOrdinal`; `Token do:` is `sema.unknownMember`. Indexing a fixed array by it is rejected as for any non-ordinal type (`sema.invalidIndexType`). `set of:` it is a hash set, not a bit set (see "Keys and `includes:`" below). `Token count` is the number of members.
- **Layout:** the tag, then the payload area at the strictest payload alignment, as large as the largest payload; the whole rounded to that alignment (`Token` above, with an 8-byte `int64` payload, is 16 bytes). The tag is the member's ordinal, stored in the declared integer (`enum Request : uint16 { … }`) or the smallest unsigned type that fits; a declared tag too small for the members is `sema.literalOutOfRange`. Codegen's type is `{ iTag, [n x iA] }`, A the payload alignment; a payload aligned to more than 16 is unsupported.
- **Default:** the first member with its payload's default (a subrange payload starts at its low bound). When that payload has no zero value (an object, a block, a `Class`, a task, a pointer, handle or C function, or a payload enum without a default; `hasZeroValue`), the enum has no default: a local needs an initializer (`sema.missingInitializer`), a class field is required (a private one is `sema.missingInitializer`), and it can't be a fixed-array element or a record field (`sema.invalidElementType`). Every message says to put a payload-less member first.
- **Payload types:** anything a local can hold: numbers, `bool`, `char`, enums, subranges, records, fixed arrays, optionals, pointers, objects, strings, containers, blocks, other payload enums. A bare container (`items: array`) is `sema.invalidElementType`.
- **Managed payloads (P13-03):** an enum with a payload that needs cleanup needs cleanup itself (`needsCleanup`, `managedPayload`), so every place that copies or drops values (locals, fields, containers, optionals, temporaries, captures) retains and releases it. Codegen does that through one retain and one release function per enum (`bob.retain.N` / `bob.release.N`, the container element callbacks) that switches on the tag and visits only the live member's payload. Construction takes its own reference to the payload; a query retains what it returns; a `case` binding retains its copy and releases it at the end of the entry. An object built only to go into a payload escapes (it's heap allocated).
- **Transitive rules:** a record field can't be a payload enum that can hold a reference (`sema.referenceInRecord`, naming the member and its payload); a payload enum is shareable between tasks only if every payload is (`sema.notShareable` names the member); it's a C type only when every payload is plain data.
- **At a C boundary** a plain payload enum crosses like a record of its size (1, 2, 4 or 8 bytes as an integer, otherwise by reference to a copy). The DLL header declares it as `typedef struct Token { uint8_t tag; union { int64_t number; … } payload; } Token;` with an `enum { Token_number = 0, … }` of its tags.
- **Recursion:** an enum that holds itself by value, directly or through an optional, a tuple, a record, a fixed array or another payload enum, is `sema.recursiveEnum`, which names the path.
- **Interfaces** write `enum Token : uint8 { number: int64; word: tokens.Span; open; }`; an exported enum's payload types must be in the interface (`sema.privateInInterface`). `extends` works as for other enums.
- **Matching:** `case t of { Token number: { [n] … } Token open, Token close: { … } }`. Labels name members without their payload (`Token number`); member ranges are `sema.notOrdinal`, anything else `sema.caseLabelNotConstant`. Covering every member makes `else` optional, as for enums. An entry's block may take one parameter, a read-only copy of the payload (`[n]` or `[n: int64]`): every label of that entry must carry the same payload type, else `sema.invalidCaseBinding` names two of them; a payload-less label, or a second parameter, is also `sema.invalidCaseBinding`. `else` never binds. Codegen compares the tag and loads the payload from a copy of the subject.
- **Queries:** `t is: Token open` is a `bool` tag test; its argument must name a member without a payload (`sema.typeMismatch` otherwise). Each payload member answers a query of its own name: `t number` gives `int64?`, nil when `t` holds another member (the payload is read only when the tag matches). A payload-less member has no query (`t open` is `sema.unknownMessage`, pointing at `is:`). A payload member named `name`, `printString`, `hash`, `count`, `value`, `ordinal`, `succ` or `pred` is `sema.memberNameClash`. The bare member form `Token number` is valid only as a case label and as the argument of `is:`; elsewhere it's `sema.missingPayload`.
- **Equality (P13-04):** `=` and `<>` are true when both hold the same member with equal payloads. The other side is checked against the enum's type (parenthesise a construction: `t = (Token number: 42)`). Every payload must be comparable (`payloadComparable`): numbers (reals by `=` on reals), `bool`, `char`, enums, bit sets, strings, objects, pointers and handles by identity, optionals of those (equal when both are nil or both hold equal values), and payload enums whose payloads all are; otherwise `sema.notComparable` names the first member that isn't. Another type on the right is `sema.typeMismatch`; `<`, `>`, `<=`, `>=` are `sema.unknownMessage` (no ordering). Codegen calls one `bob.equals.N(ptr, ptr)` per enum, which compares the tags, then only the live member's payloads.
- **Printing (P13-04):** `printString` and interpolation give the source form: `Token number: 42`, `Token word: "hi"` (string contents aren't escaped), `Token letter: 'x'`, `Token paint: Color green`, `Outer inner: (Token open)` (a nested payload enum is always parenthesised), `Token open`. Every payload must be printable (numbers, `bool`, `char`, enums, strings, printable payload enums; `isPrintable`); otherwise `printString` is `sema.notPrintable` and interpolation `sema.notInterpolatable`, both naming the member. Codegen calls one `bob.print.N(ptr)` per enum.
- **`t name`** is the live member's name (`"word"`), read from the enum's name table by tag; it never allocates.
- **Extensions** can't redeclare what a payload enum answers: `name`, `printString`, `hash` (if it can be a key), `is:`, its payload queries, and class-side `count` and its members.
- **Keys and `includes:`:** a payload enum that `=` can compare is a hashtable key, a set element and an `includes:` argument; otherwise `sema.invalidKeyType` (naming the member, for a hashtable key) or `sema.unknownMessage` for `includes:`. Its element descriptor has kind 2 and points at `bob.equals.N` and a generated `bob.hash.N(ptr) -> i64`, which hashes the tag and only the live payload (strings by contents through `bobStringHash`, reals with `-0.0` as `0.0`, optionals as their value, or as a seeded number when nil) and combines them with `bobHashCombine`, so equal values hash alike whatever the unused payload bytes hold.
- **Compile-time constants:** a payload enum is embeddable when every payload is (`sema.notEmbeddable` names the first member that isn't, such as an object). The evaluator reads the tag and the live payload back; codegen rebuilds it as `Token number: 42` would (it's never an LLVM constant, since the payload area's type is an array of integers). A record holding one is embedded field by field. Interfaces write the value as `(tokens.Token number: 42)`.
- **As errors (D9, P20-01a):** a payload enum is an error type, see "Error handling".

## Tuples (phase 17, design §3.6 D1)
`tuple [count: int32, name: string]` and `tuple [int32, string]`: a fixed group of values. The type starts with `tuple`; the literal that makes one doesn't. A tuple is an anonymous record (`RecordInfo::isTuple`, `labelled`, kind `record`) interned by `TypeTable::tupleOf` from its (label, canonical type) elements, so the same elements anywhere are the same type. It is never in `model.records`, its fields are named by the labels (`"0"`, `"1"`, … when unnamed, which `.0` can't reach) and its `typeName` is its spelling. Container and optional names don't bracket it again (`array of: tuple [int32, string]`, `tuple [int32, string]?`).
- **Types:** every element is named or none is (`sema.invalidTuple`, as is a repeated label). An element is any value a local can hold, references included; `void`, a bare block, a bare container and `Reflector` are rejected as for record fields.
- **Literals:** a literal with a label (`[count: 3, name: "x"]`) is a tuple: the parser makes a `TupleLiteral`, and an unlabeled element in it is `parse.unnamedTupleElement`. Without labels, `[a, b]` is a tuple only where a tuple is expected (a declared type, an argument, a result, the other side of `=`, a container's element, an optional of a tuple); elsewhere it's an array literal, and mixed elements there are `sema.mixedElementTypes`, with a hint to declare the tuple type or name its elements. Against an expected tuple a literal needs the same element count (`sema.wrongElementCount`), labels in the declared order (`sema.typeMismatch` naming the order), and each element converts as an argument would. An unlabeled literal takes the expected labels. With nothing expected, each element's type is inferred (`nil` is `sema.cannotInfer`). The send kind is `tupleLiteral`.
- **Access:** `t.count` reads and `t.count := 4` writes a named element, through `fieldAccess` as for records. On a message result, parenthesise: `(self pair).name`. An unknown name is `sema.unknownField`. An unnamed tuple has no element names, and its message says to take it apart.
- **Destructuring:** `[x, y] := value;` declares or assigns one local per element in order; `_` skips one. A label must match the element's label in order (`[count: c, name: _] := p`), else `sema.typeMismatch`; a label on an unnamed tuple is also `sema.typeMismatch`. Other errors:
  - the wrong count is `sema.wrongElementCount`, suggesting `_`;
  - a value that isn't a tuple is `sema.notATuple`;
  - a name repeated in the pattern is `sema.redeclared`;
  - a field is `sema.notAssignable` (take it into a local);
  - a constant is `sema.assignToConstant`;
  - a read-only local is `sema.assignToReadOnly`.

  A bracketed value on the right is checked as a tuple literal, so `[a, b] := [b, a]` swaps: the whole right side is built before any name is assigned. In a contract a pattern is `sema.contractChanges`. `for [k, v] in pairs` binds read-only names for each element of a collection of tuples. The parser takes `[` as a pattern only when it holds nothing but names, labels and commas and is followed by `:=`. Any other bracketed target is `parse.invalidPattern`. A block body may start with a pattern (`{ [a, b] := t; }`), and that isn't a parameter list.
- **Conversion:** a named tuple converts to the unnamed one with the same element types (`canWiden`), never back: `t: tuple [count: int32, name: string] := u` with an unnamed `u` is `sema.typeMismatch`. Only a literal takes labels from its context.
- **Several results:** a message answers several values as one tuple result: `-> tuple [int32, int32]` with `return [a, b];`. `return a, b;` is `sema.severalResults`, which says so.
- **Equality and printing:** `=` and `<>` compare element by element (both sides convert to their common type, so a literal on the right takes the left's labels) when every element is comparable (`payloadComparable`; otherwise `sema.notComparable` names the element). The other comparisons are `sema.unknownMessage` (no ordering). `printString` and interpolation give `[count: 3, name: "x"]`, `[3, "x"]`, with strings and chars quoted and enums qualified (`Color blue`). Every element must be printable (numbers, `bool`, `char`, enums, strings, printable payload enums and tuples); otherwise `printString` is `sema.unknownMessage` and interpolation `sema.notInterpolatable`. Codegen generates `bob.equals.N`, `bob.hash.N` and `bob.print.N` per tuple type, as for payload enums. A comparable tuple is a hashtable key, a set element and an `includes:` argument (element descriptor kind 2).
- **Layout and ownership:** an LLVM literal struct of its elements, laid out as a record, so named and unnamed tuples with the same elements share one LLVM type. A tuple needs cleanup when an element does: retains and releases visit each such element through `elementCallback`. A literal takes its own reference to each element. Destructuring and `for` patterns retain what they bind. An object built only to go into a tuple escapes (escape analysis treats a tuple element as stored, and a destructured value as escaping), so it's heap allocated.
- **Effects:** building a tuple of plain values allocates nothing, so `@[noalloc]` code may build and take apart such tuples. Returning or storing a tuple that holds a reference counts as handing over a reference. Re-assigning a local that holds a reference through a pattern counts like an assignment.
- **Elsewhere:** a tuple is shareable between tasks when every element is (`sema.notShareable` names the element). It is never a C type: a C signature with a tuple is `sema.notCType`, with a hint to declare a record. It isn't an error type, and it can't be extended (an extension names a declared type). Reflection's `perform:` passes and returns tuples like records, and its signature key spells them.
- **Compile-time constants:** a tuple is embeddable when every element is (`sema.notEmbeddable` names the element). An `@[constant]` tuple, or an array of them, is embedded like a record and iterated as usual (`for [n, word] in PAIRS`). Interfaces write the value as a literal: `[x: 1, y: 2]`.
- **Interfaces:** `.bobi` files spell tuple types in place, with module-qualified element types (`-> tuple [shapes.Tag, int32]?`). An exported signature's tuple is in the interface when all its elements are (`sema.privateInInterface` otherwise). Importers intern the same types, so tuples cross static modules and bob DLLs unchanged.
- **Not yet:** `=` on records (only tuples and payload enums compare structurally).

## Optionals (phase 5)
- Any value type can be optional: `int32?`, `Color?`, `string?`, `[array of: int32]?`.
- A class optional is still a nullable pointer. Every other optional is `{present, value}`, and an absent one holds the zero value.
- `T` converts to `T?` implicitly, and `nil` converts to any optional. `x = nil` and `x <> nil` test it. Two optionals that aren't class references can't be compared with each other; unwrap first.
- `ifNotNil:`, `ifNil:`, `ifNil:ifNotNil:` and `ifNotNil:ifNil:` unwrap any optional. Used as a value, a two-block form gives what its blocks return, of their common type: `n := (d at: "k") ifNil: { return 0; } ifNotNil: { [v] return v + 1; };` (for the value itself, `(d at: "k") ifNil: 0`).
- **`x ifNil: default` (E3, P19-01a)**, with an argument that isn't a block literal, answers the unwrapped value, or the default when `x` is nil (like `??` in Swift and C#): `n := (d at: "k") ifNil: 0;`. The default is evaluated only when `x` is nil. It must be assignable to the unwrapped type, and the answer has that type. An optional default (or `nil`) keeps the answer optional: `a ifNil: (b ifNil: nil)` is a `T?`. The send's kind is `optionalOr`. Codegen tests once and joins the two paths; the answer is owned like any send's result.

### Flow narrowing (P12-12, 2026-11-29)
Where the flow proves an optional **local or parameter** holds a value, reading it gives the value's type. Its declared type doesn't change, so it can still be assigned nil.
```bob
while cursor <> nil {
    total := total + cursor value;     # cursor: Link here
    cursor := cursor next;             # assigning a Link? ends it until the next check
}
if list = nil { return 0; }
return list value;                     # narrowed for the rest of the message
```
- **What proves it:**
  - `x <> nil` (when true), `x = nil` (when false), either way round;
  - `a and b` (both sides' facts when it's true), `a or b` (both sides' when it's false), `c isFalse` (swapped);
  - parentheses are transparent.
- **Where it applies:**
  - an `if`'s branches;
  - after an `if` whose branch always leaves (`return`, `fail`, `break`, `continue`): `if x = nil { return 0; }` narrows `x` after it;
  - a `while` body, and after `while x = nil { … }` when the body has no `break`;
  - the right operand of `and` / `or`.
  - After an `if` with two branches that both carry on, a local is narrowed only if it is in both.
- **Assignment:**
  - Assigning a non-optional value narrows the local. Assigning an optional (or nil) ends it.
  - `y := x` with a narrowed `x` declares `y` with `x`'s declared (optional) type, narrowed.
  - `y: T? := value` starts narrowed.
- **What ends it, so a narrowed read is always sound:**
  - **Loops:** at the start of a `while`, `for` or `loop`, and of any send with block arguments (`do:`, `timesRepeat:`, `ifNotNil:` …), every local assigned anywhere inside it stops being narrowed. The body may run again after the assignment.
  - **Inlined blocks:** each block of a send starts from the state before the send. What a block proves never reaches its sibling (`ifNil:ifNotNil:`, case entries) or the code after the send.
  - **Blocks that run as their own function** may run at any later time. Inside one, only narrowed parameters (read-only) stay narrowed. A local such a block assigns is never narrowed again in that message, since any later send could run the block.
  - **`defer` bodies** run when their scope ends (P25-04). One sees the facts from where it's written, except about locals that a later statement of its scope assigns, another `defer` included. What it proves or assigns has no effect on the code after it. A local it assigns is never narrowed again in that message once the body is over, as for blocks. `defer ifFailed` follows the same rules.
- **Never narrowed:**
  - fields, since a send could change them;
  - `@[weak]` locals, which can become nil at any moment;
  - locals whose `address` is taken anywhere in the message, since unsafe code could store nil through the pointer.
- **What a narrowed read is:** the operand of `x = nil` / `x <> nil` and the receiver of `x ifNil:` … stay optional, so existing checks keep working. Nothing carries across `post` or the `error` section.
- **The model and code:**
  - `SemanticModel::narrowedReads` holds the narrowed identifier reads (typed as the value);
  - codegen loads the optional and takes its payload. A narrowed record optional's fields are reached in the payload, so `p.x := 1` works.
  - The analysis is in `analyzerNarrowing.cpp`.

### `supports:` (P25-01, 2026-12-26)
`obj supports: T` asks whether an object is a `T`, a class (or a subclass of it) or a protocol. It's a `bool`, and narrows like `x <> nil`:
```bob
if a supports: Barker { a bark; }                    # a: Animal
if a <> nil and (a supports: Dog) { a tricks; }      # a: Animal?
```
- **What it narrows:** a local, a parameter or `self`, by the rules above (branches, early exits, `and`/`or`, loops, assignment, blocks). It says something only when it's true. Any other receiver, a field for example, gives just the `bool`.
- **A narrowed object keeps its own type too** (decided 2026-12-26). Each read has one ordinary type out of those the object is known to have, picked by its use:
  - as a receiver, the first that understands the message: the most specific class, then the protocols;
  - where a type is expected (an argument, a result, an assignment), the first that converts to it;
  - otherwise the most specific class.
  So failures, `@[noalloc]`, escape analysis and dispatch follow the type the send goes through. `SemanticModel::supportedReads` has all the types of such a read.
- **`b := a` with a narrowed `a`** declares `b` with `a`'s declared type, narrowed the same way. Assigning a narrowed local to an existing one carries what was proved.
- **The argument** is the name of a class or protocol (`sema.supportsType`). For a class value, use `isKindOf:`.
- **An answer that's already known is an error:** `sema.alwaysSupports` when the type says so (or an earlier test did), `sema.neverSupports` when no object can be both. The hierarchy is closed, so every class is known, except where another module's code is unseen: an imported class with private subclasses, and protocols that cross modules.
- **An optional receiver** is `sema.optionalReceiver`; check for nil first.
- **Parentheses:** a keyword message binds loosest, so `x supports: Dog and y` would ask about `Dog and y`. That's `sema.supportsNeedsParentheses`, with a fix-it.
- **Reserved:** declaring `supports:` in a class or protocol is `sema.reservedSelector`.
- **Code:** `SendKind::objectSupports`, `classInfo` the type asked about. It loads `isa` and calls `bobClassIsKindOf` (the superclass chain) or `bobClassConforms` (the class's conformance list). Both exist at every reflection level and in freestanding programs; classes copied into several images match by identity. It never fails, allocates or keeps the object.

### `case` over classes (P25-02, 2026-12-26)
```bob
case shape of {
    Ring: { return shape hole; }                     # a more specific class goes first
    Circle: { return shape radius; }
    Named: { [n] return n weight; }                  # a protocol
    Shape: { return 0; }                             # everything else
}
```
- **Entries** name classes and protocols; anything else is `sema.caseLabelNotType`. An entry takes the objects that are a kind of what it names and that no earlier entry took. It works as a statement and as an expression.
- **Inside an entry with one label**, a subject that is a local, a parameter or `self` is narrowed as by `supports:`. `[c]` names the object, for any subject (**decided 2026-12-26**): read-only, with the class the entry names. For a protocol it has the subject's type, narrowed. With several labels nothing is narrowed, and `[c]` has the subject's own type. `else` proves nothing.
- **Coverage.** Without an `else`, every class the object can have needs an entry that takes it (`sema.caseNotExhaustive`, naming up to five). That includes the subject's own class, since a plain `Shape` can exist, unless it's abstract. An entry for the subject's own type takes all that's left, private subclasses of another module too. So unless the subject's class is abstract, a complete `case` has that entry or an `else`, and a subclass added later is no error there. With an abstract one, leaving that entry out makes a new subclass an error.
- **A protocol as subject** needs an `else` or an entry for the protocol itself, whatever implements it now.
- **Unreachable entries are errors:** `sema.overlappingCaseLabels` when earlier entries take everything it would, `sema.neverSupports` when no such object can exist (the rule of `supports:`).
- **The subject** can't be optional (`sema.invalidCaseSubject`: check for nil first) or a class value.
- **Code:** `SemanticModel::caseRanges` has a range per label with `classInfo` set, or null when the entry takes everything. The subject is evaluated once, its `isa` loaded once, and each label is one test as for `supports:`. What happens to `[c]` in an entry happens to the subject for escape analysis. `ClassCoverage` (`analyzerClassCase.cpp`) does the counting.

## Strings (phase 5)
- `string` is a value that no holder ever sees change, so copying is free. Its bytes are always valid UTF-8. Strings aren't NUL-terminated and may contain zero bytes.
- **Layout: 16 bytes, two words** (`BobStr` in `objectModel.h`; the user's choice, 2026-11-29):
  - **Inline**, up to 15 bytes: the bytes in place, and the top byte holds `0x80 | count`. Nothing is allocated or reference counted.
  - **Heap**: a pointer to a reference-counted buffer (`BobString`, which also stores the count) and the byte count.
  - **Zeroed** is the empty string, so records, fields and optionals start out holding `""`.
  - Strings the runtime builds are inline when they fit. Either form may hold any length, so nothing assumes a short string is inline, and equality and hashing look only at the bytes. The runtime's own metadata (class names, selectors) points at immortal buffers, which `c name` and the reflection arrays hand out in heap form.
  - The count comes from the value itself, so `s bytes count` and `s isEmpty` never read memory.
  - Retain and release touch only a heap buffer: an inline string, or a literal, costs nothing.
  - Runtime string functions take each string by address (`const BobStr*`) and return one through an `out` pointer, so the C ABI is the same on every platform.
- `s := s + a + b …` on a string variable compiles to one `bobStringAppend`. If nothing else holds its heap buffer (count 1, not a literal, not one of the parts), it grows in place, doubling its room, so appending in a loop is linear. A result that fits stays inline. Otherwise it's copied first. Any other `a + b + c …` chain is one `bobStringConcatN`, with one allocation at most for the whole result and none when it fits in 15 bytes.
- `=`/`<>` compare the two words first, then byte counts and bytes. Comparing, hashing and copying work 8 bytes at a time. `s bytes at:` and `for b in s bytes` read the bytes inline, with no runtime call.
- Literals are inline constants when they fit, else immortal buffers in read-only data: no allocation and no refcount traffic.
- `char` is a Unicode scalar value (`'é'`, stored as `uint32`): `c value`, `c asString`, `char fromValue: n` (`char?`), and comparisons.
- There's no `size`, `length`, `count` or integer `at:` on a string (`sema.unknownMessage` says which view to use). Pick a view:

| View | Elements | `count` | Indexing |
|---|---|---|---|
| `s bytes` | `uint8` | bytes | `s bytes at: n` (bounds-checked) |
| `s codepoints` | `char` | Unicode scalars | — |
| `s graphemes` | `string` | extended grapheme clusters (UAX #29, Unicode 16.0) | — |

  Views are iterable with `for` and `do:`. A view is the same string, so no copy is made.
- `+` concatenates two strings (`"n = " + n printString`; other types need `printString`).
- **Interpolation** (P12-15, Swift's form): `"n = \(n), next \(n + 1)"`. Each `\(…)` holds any expression whose type `printString` takes (strings, numbers, `bool`, `char`, enums) and converts it the same way. Anything else is `sema.notInterpolatable`; an optional asks to be unwrapped first.
  - The whole string is one `bobStringConcatN` (`bobStringConcat` for two pieces), so one allocation at most, none when the result fits in 15 bytes. A lone `"\(s)"` of a string is `s` itself; of a number, just its `printString`.
  - Converted pieces are temporaries released at the end of the statement. Interpolating a value doesn't make it escape.
  - The pieces are evaluated left to right. An interpolated string is never a compile-time literal constant (it isn't folded); in `@[compiletime]` code it runs like any other expression.
- `=` and `<` compare byte-wise, which for UTF-8 is codepoint order.
- `startsWith:`, `endsWith:`, `includesSubstring:`, `isEmpty`.
- `s split: ","` gives `array of: string` (empty pieces are kept), and `", " join: parts` joins one.
- `x printString` works on numbers, `bool`, `char`, enums (the member name) and strings. Reals print up to 15 significant digits, so the output isn't yet the shortest form that round-trips.
- `s toUtf8` gives `array of: uint8`. `string fromUtf8: bytes` gives `string?`, nil if the bytes aren't valid. `string fromUtf8Lossy: bytes` replaces each invalid byte with U+FFFD.
- The grapheme tables are generated from the UCD by `tools/unicodegen` (see building.md). The runtime's segmenter passes all of Unicode's `GraphemeBreakTest.txt` (`Unicode.GraphemeBreakConformance`).

## Containers (phase 5)
Element types are inferred. You write `array of: T` (or a similar type message) only when the compiler asks for it.

| Type | Written | Notes |
|---|---|---|
| `array` | `[1, 2, 3]`, `a: array;`, `array of: T` | 0-based, bounds-checked (`index out of range`) |
| fixed array | `array of: T by: Opcode`, `array of: uint8 by: [0 to: 511]` | stored inline, `at:` takes the index type, so there's no bounds check |
| `dictionary` | `d: dictionary;`, `dictionary of: V` | keys are always `string` |
| `hashtable` | `h: hashtable;`, `hashtable keys: K values: V` | keys are integers, enums, `char`, `bool`, strings, and payload enums and tuples that `=` can compare (`canBeKey`); each has [`hash`](#hash-gn10) |
| `set` | `s: set of: string := ["a"];`, `s: set;` | a bitmask when the element is an enum (above) |

**Large values in code generation.** Fixed arrays and records are values, copied on assignment. When one is 256 bytes or more, the code generator turns storing it into memory operations (`codegenAggregates.cpp`): zeroing becomes `memset`, another constant a `memcpy` from read-only data, and a copy (`b := a`) a `memmove`. LLVM's instruction selector can't handle whole values of tens of kilobytes.
- **Parameters and results** (P11-18): bob's own functions, at every optimisation level, take a large parameter as a pointer to a copy the caller makes, and answer a large result through a pointer to a temporary in the caller that comes first among the parameters. That covers messages, overrides, blocks, thunks and calls through any function pointer, since every function and call of the module is rewritten the same way after code generation, so separately compiled modules agree. Inside, reading a field or element reads just that part (a GEP and a small load), and storing the value copies it with `memmove`. A C function never sees the rule: C signatures pass records by their own rule (above), and C has no arrays by value.
- A large local still lives on the stack, and Windows gives the main thread 1 MB. A record or fixed array near that size overflows it; keep one that big in an object field or a heap `array`.
- **Stack overflow** (P34-07). A function touches each page of a large frame as it takes it, on every target, so it meets the guard page below the stack and can't step over it onto other memory. `codegen/stackProbes.cpp` asks LLVM for this in the code itself (`"probe-stack"="inline-asm"`, for the targets that `probesStackInCode` in `shared/target.h` names); on Windows LLVM calls `__chkstk`.
  - **On Linux and macOS** a program then traps: `bob: runtime trap: stack overflow`, exit 101. That holds for its first thread and those bob starts. It ends with the signal (`SIGSEGV`, `SIGBUS`) instead on a thread that C started, in a library loaded by a program that isn't bob's, when a C library set a handler for that signal before the program started, and mostly when C code with a large frame isn't built with probes.
  - **On Windows** the process ends with `0xC00000FD`, without a message.

**Fixed-array types and elements** (P11-18)
- **Constants in a type** (analyzerTypeConstants.cpp): a subrange's bounds, and values that fill in a generic class, are literals, enum members, `Target` messages, `@[constant]`s, and `+`, `-`, `*`, `/` and `%` of those: `array of: Packet by: [0 to: SIZE - 1]`. They're folded in the analyzer as int64, before any code runs. Anything else is `sema.invalidTypeConstant`: a constant whose value takes a message, a result past int64, dividing by zero, and a constant that's itself calculated in a unit whose arithmetic wraps or saturates. A module's interface has the bounds worked out.
- A subrange written inline (`[0 to: 3]`) is one type wherever it's written, so `array of: int32 by: [0 to: 3]` written twice is one type: one can be assigned to and passed as the other. A named subrange (`type Index := 0 to: 3;`) stays its own type.
- A record inside a fixed array changes in place: `(a at: i).x := 5`, `(a at: i).inner.v := 7`, `(m at: 1) at: 2 put: 3` on a fixed array of fixed arrays. The path must start at a variable or field that can be assigned: a local, a field of a record local, or a field of an object (`(items at: 2).x := 20`, and plainly `pos.x := 1`, `other.pos.x := 1`). A read-only parameter is `sema.assignToReadOnly`; anything else, such as a message's result, is `sema.notAssignable`.
- **First value.** A fixed array's elements and a tuple's parts start as their own defaults: `""`, an empty container, `0`, a record's zeros, `nil` for an optional. Nothing makes an object, a block, a `Class`, a task, a pointer, handle or C function, or a payload enum without a default (`hasZeroValue`), so a type that holds one directly, at any depth of fixed arrays and tuples, has no default (`Analyzer::needsFirstValue`). Neither has a plain `Task`, `TaskPool` or `Semaphore`:
  - a local or a `@[threadLocal]` variable needs a value (`sema.missingInitializer`), in compile-time code too;
  - a public or readable class field has to be given when constructing, and a private one needs an initializer (`sema.missingInitializer`).
  - The message names the optional form, `array of: Car? by: [0 to: 3]`, `tuple [Car?, int32]` or `Semaphore?`, which starts as `nil`. No objects are made for the elements, as `c: Car;` does for one: that would hide the allocations, and a protocol or an abstract class has none to make. Until P11-22 all of these were null pointers.

**Inference**
- From a literal: `[1, 2]` is `array of: int32`. A typed element steers untyped literals, so `[1, 2.5]` is `real64`.
- From the first store into a bare `array`/`dictionary`/`hashtable`/`set` local, field or `[array]` result: `add:`, `at:put:`, an assignment, or a returned value. Later stores must match.
- Reading the elements before anything is stored is `sema.cannotInferElement`. So is never storing anything.
- A `set` whose first element is an enum's member is a bitmask, like a declared `set of: Color` (P33-14). `count` and `isEmpty` work before that too; a `count` sent there is an `int64`, as for other containers.
- Message **parameters** must spell out the element type (`(nums: array of: int32)`). For a message that works with any element type, extend `array of: T` in a `generic` block (§ Generics).
- **Mixed literals**: the elements must share a type. Values that convert to one type give it (`[1, 2.5]` is `real64`), and objects that share a superclass or protocol give that class or protocol. Anything else is `sema.mixedElementTypes`, which names the types (there are no inferred unions; removed 2026-11-27).

**Value semantics**
- Containers are values. `b := a` shares one buffer until either variable changes it, which copies it first.
- An empty container is a null pointer, so declaring one allocates nothing.
- Mutating sends need a variable or field as the receiver (`sema.notAssignable`).
- An argument or operand read before a later part of the same expression changes the variable keeps the value it had: `f: xs with: (xs add: 3) count` passes `xs` without the 3 (`SemanticModel::heldReads`).
- Reading a container in the statement that changes it doesn't make the change copy it: `items at: i put: (items at: i - 1)` and `items add: items count` work in place, whether `items` is a variable, a field, captured by a block, or `self` in a `@[mutating]` message.
- `s := s + …` appends in place when nothing else holds the string, for a field (`text := text + line`) as for a variable. If a later part changes `s`, the result still starts with what `s` held before (`s := s + s cut`).
- `for` and `do:` keep their own reference to the container while they run, so the body can reassign the variable safely, and a change to it copies it first. So the elements can't go away either, and the loop's variable has no reference of its own to one, unless a block captures it (`Generator::borrowedLocals_`).

| Messages | Containers |
|---|---|
| `count` (`int64`), `isEmpty` | all |
| `at:`, `at:put:` | arrays and fixed arrays (index), dictionaries and hashtables (key; `at:` gives `V?`) |
| `swap: i with: j` | arrays and fixed arrays: exchanges two elements |
| `add:`, `includes:`, `first`, `last`, `removeLast` | arrays (`first`/`last`/`removeLast` trap when empty) |
| `at:ifAbsent: { return default; }`, `includesKey:`, `removeKey:`, `keys`, `values`, `keysDo:`, `keysAndValuesDo: { [k, v] }` | dictionaries and hashtables |
| `add:`, `remove:`, `includes:` | sets |
| `do: { [each] }`, `for x in c { }` | arrays, fixed arrays, sets; `do:` on dictionaries and hashtables visits values |

- `for` over a dictionary or hashtable is `sema.notIterable`. Iterate `d keys` or `d values`, or use `keysAndValuesDo:`.
- `main:`'s `args` is an `array of: string`: the command-line arguments after the program name, on Windows split by the Windows rules and converted to UTF-8; on Linux and macOS as the system passes them ("Programs and messages").

### `hash` (GN10)
Every type that can be a key (`canBeKey`) answers `hash -> uint64`: integers and what's made from them (subranges, distinct types, `ThreadId`), enums, `bool`, `char`, strings, and the payload enums and tuples that `=` can compare. Nothing else does.
- **Equal values have equal hashes.** So does a number in another type, as `=` widens it first: `x asInt8 hash = x asInt64 hash`. A string's is made from its contents, a payload enum's from the member and its payload, and a tuple's from its elements, not their labels. In a payload or an element, an object counts by identity.
- **Different values can have the same hash.**
- **Don't save it.** The number differs between two runs of a program ([the seed](#the-seed-of-the-hashes-p33-04)), and may from one version of bob to the next. A `hash` in compile-time code isn't the program's either.
- `uint64` is also what it answers for a distinct type of `uint64`.
- It needn't be the number a hashtable uses itself, and nothing sends `hash` for a table: a class's own `hash` is an ordinary message that doesn't make its objects keys.
- An extension can't declare it on a type that has it (`sema.extensionClash`), and a payload member can't have that name (`sema.memberNameClash`).
- It allocates nothing, so `@[noalloc]` code can send it.
- Integers, `bool` and `char` have it from the core, the others from the compiler (`SendKind::hashValue` for all). `Generator::valueHash` makes it, as it does the hash of a payload enum or tuple for a table, and the send passes that through `bobHashWord`, which seeds it and spreads it over all 64 bits, so `k hash % n` is a fair choice of `n`.

### The seed of the hashes (P33-04)
Every hash depends on a seed, so nobody can choose keys that all land in one slot of a program's tables: string, integer, enum, payload enum and tuple keys alike, and what `hash` answers.
- **A hosted program picks a random seed as it starts.** So `do:`, `for`, `keys`, `values`, `keysDo:` and `keysAndValuesDo:` on a dictionary, hashtable or hash set may go in another order in the next run. Within a run, a table that isn't changed keeps its order. Enum sets are bitmasks and go by the enum's order.
- **`BOB_HASH_SEED=n`** in the environment is the seed instead: the same `n` gives the same hashes and the same order. `n` is a decimal number from 0 to 2^64 - 1. Unset and empty mean random. With anything else the program writes `bob: BOB_HASH_SEED isn't a whole number from 0 to 18446744073709551615, so this run has a random seed` to standard error and runs.
- **The seed is 0** in compile-time code, so that the same source gives the same program, and in freestanding programs, which have no source of random numbers. A freestanding program shouldn't have tables keyed by what strangers choose.
- **A program and the bob DLLs it imports share one seed**, `bobrt.dll`'s (`libbobrt.dylib`'s on macOS). A DLL for C (`bobc --dll`) has its own runtime, and picks its seed as it's loaded.
- **Where it comes from:** on Windows, the processor's random numbers (`RDRAND`), mixed with the clocks, the thread's id and the stack's address in case it has none; on Linux, `getrandom`; on macOS, `arc4random_buf`.
- **How it's used** (`core/tables.cpp`): the seed gives three secret numbers. One is part of what's multiplied and one is the multiplier, since keys that collide under every seed can be made when the multiplier is known. Whole words (`bobHashWord`) keep different hashes for different values. Strings fold the 128-bit product of each eight bytes, and end with the length. `bobHashCombine` adds a tuple's element or an enum's payload in the same way.
- The seed isn't a cryptographic key. A program that shows its hashes, or the order of a big table, to whoever chooses its keys gives something about it away.

**Runtime representation**
- Strings, arrays and tables are runtime buffers with an object header (`src/shared/objectModel.h`), counted by the leak report.
- **Writing an element** (`xs at: i put: v`) copies the array first when something else holds it too. At -O1 and above the usual case, an array nobody else holds, is checked inline, and only once for as long as nothing can share the array (`uniqueArrays.cpp`): after a write, the next ones to the same variable skip the check until the code calls another message or a block, counts a reference that isn't a string's, or stores a reference somewhere. So a loop that only reads and writes elements checks on its first pass. What a program does is the same; only the repeated question goes.
- **`xs swap: i with: j`** checks both indexes (and that the array isn't shared) before it changes anything, then exchanges the elements in place. The array holds both before and after, so no reference is counted: that's what it saves over reading both and writing them back. `i` and `j` may be the same. An extension can't declare it on an array (`sema.extensionClash`). It's `@[noalloc]` on a fixed array only, as a dynamic one may have to be copied first.
- **Array memory in the IR.** Reads of an array's variable, of its header, and element accesses of numbers (over one byte) and strings carry TBAA tags as three kinds of memory that don't overlap, so LLVM needn't read the variable and the count again after each write. Accesses through pointers have no tag. Bytes don't either: an array of them may be a pool that other things are placed in.
- Generated code describes each element type to the runtime with a `BobElementType`: its size, retain/release callbacks, and whether equality and hashing use the raw bytes (kind 0), string contents (kind 1) or its own `equals` and `hash` callbacks (kind 2, payload enums).

## Compile time (phase 6)
Compile-time code is ordinary bob, type checked like everything else. `bobc` compiles it with the same code generator and runs it inside the compiler (an LLVM ORC JIT) against a build of the runtime linked into the compiler (`bobrtHosted`). Its results are embedded in the program.
- Each item gets its own JIT, which compiles the whole unit, so it costs a fraction of a second. A constant or `@[compiletime] (…)` that is a bare literal (a number, `bool`, `char` or string, of a number, `bool`, `char` or string type) skips that: its value is the literal's, converted to the constant's type, with nothing run. This keeps generated bindings with hundreds of constants (`WM_*`) fast to compile.

**Constants**
- `@[constant] NAME := expr;` or `@[constant] name: T := expr;` at unit level declares an immutable constant, computed during compilation.
  - With a type, the value converts to it as an initializer would (`@[constant] mask: uint64 := 255u8;`).
  - **Untyped constants.** Without a type, and with a value that's a bare literal (`15`, `-2147483648`, `1.5`, no suffix), the constant stands for that literal: each use takes the type its context wants, exactly as the literal would there.
    - So `WM_PAINT := 15` is a `uint32` compared with a `uint32`, a `uint8` passed as one, and a `real32` where one is wanted. `STYLE_A or STYLE_B` adapts as a whole, as `256 or 1024` does.
    - The value is checked against that type at each use: `the constant BIG (300) doesn't fit in 'uint8'` (`sema.literalOutOfRange`).
    - Where nothing wants a type (`x := WM_PAINT`), it's the smallest of `int32`, `int64` and `uint64` that holds the value (`real64` for a real).
    - Any other value (an expression, a suffixed literal, a string) makes an ordinary constant of its own type. A written type always wins: `@[constant] TYPED: int32 := 15;` is an `int32` everywhere.
    - Interfaces keep the distinction (`@[constant] WM_PAINT := 15;` is written without a type), so uses in importing units adapt too. Tools see it as `ConstantInfo::untyped`. Constants have no runtime metadata, so there's nothing to mark there.
  - The name's case doesn't matter.
  - `@[compiletime]` on the value is allowed but redundant.
  - A constant needs a value (`sema.invalidConstant`).
- A unit-level declaration needs `@[constant]`, or `@[threadLocal]` ("Thread-local variables" below); any other is `sema.unitLevelVariable`. There are no variables all threads share.
- Constants are visible in every message, and may refer to each other in any order. They're evaluated in dependency order, and a cycle is an error (`sema.constantCycle` or `compiletime.cycle`).
- Assigning to one is `sema.assignToConstant`. A constant's value must be **embeddable**: numbers, `bool`, `char`, enums, subranges, enum sets, strings, records, payload enums, tuples, fixed arrays and optionals of those, or arrays, sets, dictionaries and hashtables of those (`sema.notEmbeddable` otherwise; objects and blocks exist only while code runs). Pointers, vectors and `@[union]` records aren't.
- A value whose type can't be worked out (`nil`, `[]`) is `sema.cannotInfer`: write the type.
- **How constants are embedded:** strings and arrays become immortal read-only objects shared by every use (a 256-entry table exists once in the binary). Records and scalars become immediate constants. Dictionaries, hashtables and hash sets are rebuilt where they're used.
- Constants have value semantics like any container: `mine := TABLE; mine add: x;` copies first.
- A `{ … }` group at unit level must be a `@[compiletime] { … }` block (`sema.unitLevelCode`). A bare statement there (`self setUp;`) is `sema.unsupported`.

**`@[compiletime]`**
- `@[compiletime] msg …` can be sent only from compile-time code (`sema.compileTimeOnly`). It isn't compiled into the program.
- A static module can export one in its interface, on a class: `@[static, compiletime] msg parse: …`. Its code goes into the module's library, and programs that import the module run it while they compile.
- `@[compiletime] (expr)` inside a message is computed once, while compiling, and its value is embedded, so it must be embeddable too (`sema.notEmbeddable`).
- `@[compiletime] { … }` (at unit level or in a message) runs while compiling and leaves nothing behind. It's meant for checks such as layout asserts.
- Compile-time code sees constants, types, and messages. It doesn't see the variables of the message it's written in (`sema.undeclared`), because those don't exist yet.
- Ordinary messages can be called from compile-time code too.
- Compile-time code can't call a C function itself (`sema.invalidExtern`). An ordinary message it sends may; whether that runs is under "Across the boundary" below.

**`compiler`**: an object that exists only in compile-time code (`sema.compilerOutsideCompileTime` elsewhere).
- `compiler error: "…"` fails the compilation with that message, reported at the line that sent it (`compiletime.error`). In an imported module's message, it's reported at the importing program's constant, expression or block.
- `warning:` and `note:` report without failing (`compiletime.warning`, `compiletime.note`). It understands nothing else (`sema.unknownMessage`).

**Imported modules for another system** (design §11.7, LD5): compile-time code runs where `bobc` does, so with `--target=` naming another system it can't run code of an imported module. Constants the module exports still work, as their values are in its interface. A constant, expression or block that reaches the module's code is `compiletime.otherTarget`.

**Failures:** compile-time code that traps (`division by zero`, `index out of range` …), or runs for more than 20 seconds, makes the compilation fail with `compiletime.failed`, naming the constant or block. The compiler itself isn't affected. On macOS code that runs too long can't be stopped, so `bobc` runs no more compile-time code after it.

**`meta`** is a reserved unary message on any value or type. It's always answered from static types, and never evaluates its receiver. A query the type doesn't have (`int32 meta count`, `Point meta members`) is `sema.unknownMessage`. `self meta` in a unit's own message, and `meta name` of an expression that has no name, are `sema.invalidMeta`.

| Query | Result |
|---|---|
| `x meta size`, `x meta alignment` | `int64` bytes, as laid out on the target (a class gives its object size, header included) |
| `x meta typeName` | `string`, e.g. `"Point"`, `"array of: int32"`, `"block { int32 -> bool }"` |
| `x meta name` | the variable's, field's or type's name |
| `x meta type` | the same information, for the type (so `self meta type fields` works) |
| `T meta count` | members of an enum (not one with payloads), elements of a fixed array, values of a subrange, fields of a record |
| `Color meta members` | `array of: Color` |
| `c meta elementType` | `meta` of a container's or optional's element type |
| `T meta fields` | `array of: FieldMeta` (`name`, `typeName`, `offset`, `size`), the same class as `c fields` (Reflection). Outside compile-time code it's an array built where it's used, from constants, with no reflection level needed. Outside the class, only public fields |
| `b meta parameters` | a block's or C function's parameters, `array of: tuple [label: string, typeName: string]` (label `""` when unlabelled) |
| `b meta resultType` | `meta` of its result type (`void` for none) |
| `b meta context` | what the block captures, `array of: tuple [name: string, held: string]`: held is `"reference"` (a stack block works on it in place), `"box"` (a heap closure shares it with the frame) or `"copy"` (a heap closure that only reads it, or a started block); a `context:` entry appears under its own name, and only if the block uses it |
| `b meta escapes`, `b meta escapeReason` | `bool`, and why (`""` when it doesn't): escape analysis's answer |
| `b meta representation` | `"inlined"`, `"function"` (captures nothing: no environment), `"stackFunction"`, `"heapClosure"` or `"cFunction"` |

- **Block queries (D18, P19-08d).** `parameters` and `resultType` are about the type. The other four are about one block, so `b` must be a block literal, `{ … } context: […]`, or a variable given one of those once and never assigned again; anything else (a parameter, a field, a reassigned variable, a type) is `sema.invalidMeta`. Their answers come from escape analysis, after the whole unit is checked: the analyzer records each query (`blockMetaQueries_`), works out the block once checking is done, and fills the constant in after `analyzeEscapes`. `sema::blockRepresentation`, `blockEscapes`, `captureHolding` and `capturedName` (in `semanticModel.h`) compute them, and code generation and `--explain-dispatch` use the same functions; the explain-dispatch block line ends in `[representation]`.

- The layout rules live in the semantic library (`layout.h`).
- `Layout.MatchesTheCodeGenerator` checks them against LLVM's for every kind of type.
- Not yet: unrolling compile-time loops over `meta fields` into code (splicing), `compiler readFile:`, and synthesising messages or classes.

## Modules and libraries (phase 7)
The model is Object Pascal's units (design §11.5).

**Units and sections**
- `module name, 1.4.11` and `lib name, 2.0.0` units are compiled on their own.
- Their unit-level declarations go in an `interface { … }` section, which is what importers see, or `implementation { … }` (or no section), which stays private.
- An interface declaration can't use an implementation type (`sema.privateInInterface`). That includes what an `@[alias]` stands for, and the private fields of an exported class, because importers need its layout. It also rules out a dictionary or hashtable constant.
- A program has no sections (`sema.sectionInProgram`).

**Building**
- `bobc geometry.bob` writes `geometry.lib`, a static library.
- `bobc -c geometry.bob` writes `geometry.obj` instead.
- For `--target=linux` and `--target=macos` they're `libgeometry.a` and `geometry.o` (`shared/target.h`).
- Both also write `geometry.bobi`, the interface:
  - the interface declarations in bob syntax, without bodies;
  - every type spelled out, and every name qualified by its module;
  - constant values as literals;
  - escape summaries, as `@[keeps: "self p"]`, and what a message stores in its receiver, as `@[holds: "p"]`;
  - field initializers marked `@[initialized]`;
  - protocol defaults marked `@[default]`;
  - generic blocks as source (§ Generics, "In modules");
  - a header with its own fingerprint and those of the interfaces it was compiled against, and outside the fingerprint what `--make` needs: `built:` (options, target and compiler), `source:` (the file it was compiled from) and `runs:` (the modules whose code its compile-time code ran).
- Importers read it with the ordinary parser and analyzer. It never needs editing.

**Importing**
- `import geometry, 1.4;` looks for `geometry.bobi` in the source file's directory, then in each `--module-path=` directory (`sema.importNotFound`), each with its platform folders first (below). When the name is one of the unit's own namespaces (or a namespace inside one), the error says namespaces are opened with `use`.
- `import x, 1.4;` accepts 1.4.0 and later with the same major version (`sema.importVersion`).
- Imports are transitive.
- A program links the `.lib` (or `.obj`) next to every interface it loaded.
- If a module was compiled against a different interface of one of its dependencies than the one now present, compilation fails: `sema.staleModule` names the module to recompile.
- **`sema.otherTarget`** (LX-03): the module was compiled for another system than this unit (`bobc --target=`), as its interface records. Compile it again for this one.
- **`sema.notOnTarget`** (MX-04, TG-06): the target doesn't have it. Its processor: on macOS, which is arm64, a port's `contents`, `@[interrupt]`, and every `Cpu` message but `pause`. Its system: on Linux and macOS, `ThreadOptions apartment:`. Not in an unused side ("Conditions decided when compiling").
- **`sema.otherCompiler`** (a warning, P12-44): the module's code was made by another `bobc`, as its interface records (docs/building.md "Make mode"), so class layouts and runtime calls may differ even though the interface fits. It's checked for every module loaded, imported directly or not, by `bobc` only: tools that analyze without linking don't report it.
- A change to implementation code only doesn't change the fingerprint, so nothing else needs recompiling. The code of a generic block in the interface is part of it.

**Platform folders (TG-04)**

A module can have a version for each system or processor, in a folder named `platform`. `moduleSearch.cpp` chooses for the analyzer, `--make` and the tools alike.
```text
app.bob                          # import clipboard;
platform/windows/clipboard.bob
platform/linux/clipboard.bob
platform/unix/paths.bob          # Linux and macOS share one
```
- **The order.** In each folder searched, the first of these that has the module is taken, before the next folder is looked at:
  1. `platform/<os>/<architecture>/`
  2. `platform/<os>/`
  3. `platform/apple/`, for macOS
  4. `platform/unix/`, for Linux and macOS
  5. `platform/<architecture>/`
  6. the folder itself
- **The names** are the members of `TargetOs` and `TargetArchitecture`, in lower case: `windows`, `linux`, `macos`, `none`; `x64`, `arm64`. A freestanding or UEFI program looks in `platform/none/`, never in `platform/windows/`.
- **A tie is an error, `sema.ambiguousImport`** (TD3): a module in 5 as well as in 2, 3 or 4, and not in 1. Neither folder is more specific. The error names both files; put the one to use in `platform/<os>/<architecture>/`. `--make` finds it first and reports it without the code.
- **Which files count.** With `--make`, in each of these folders `name.bob`, else `name.bobi`. Without it, only `name.bobi`, so compile the version you mean first: one that isn't compiled is passed over.
- **A file inside a platform folder** looks in the folder that holds `platform` first, platform folders included, and then in its own. So it can import shared modules, and gets the same version of a platform module as the rest of the program.
- **Only for other systems:** `sema.importNotFound` says so: "there's no 'clipboard' for linux; found it for windows".
- **The other versions aren't opened,** so their mistakes don't show, and their compile-time code doesn't run. `--check-targets=` (below) opens them.
- **`--make -v`** says which file each module is. With `--unit-output-dir=`, the versions share one `.lib` and `.bobi`: `--make` compiles the module again when the version it was built from isn't the one it now means.
- **Tools** have no `--target=`. A document in a platform folder is for that system; any other is for the system the tool runs on. Of several open versions of a module, each document gets the one for its own system. A rename changes only the version it reaches.

Tests: `PlatformFolders.*`, `ToolingOrder.OfAPlatformsVersionsTheRightOneIsMeant`.

**Checking for several systems (TG-07)**

`bobc --check-targets=windows,linux,macos app.bob` checks the program and every module it imports for each of the systems, on any of them. It builds nothing and writes no file.
```text
platform/windows/clipboard.bob:6:13: error: 'clipboard copyImage:' is only there for windows, not for linux (platform/linux/clipboard.bob) [sema.versionsDiffer]
app.bob:12:9: error: 'ThreadOptions apartment:' is for COM, which only windows has, and this program is for linux (for linux) [sema.notOnTarget]
```
- **Every module is read from its source,** chosen as `--make` chooses it. A module with only a `.bobi` is used as it is. Warnings show for all of them.
- **Each message ends with the systems it's for;** what several have in common is said once. A unit isn't checked for a system when a module it needs has errors there: `bobc: didn't check 'app.bob' for linux: 'clipboard' has errors`.
- **The versions of a module must match in everything a caller can write** (TD6), used by the program or not. Otherwise it's `sema.versionsDiffer`. Each is compared with the version of the first system named. An ordinary build doesn't compare them.

| The same in each version | May differ |
|---|---|
| exported names, and what kind of thing each is | what isn't exported |
| a message's types, as written (`Word` matches `Word`, whatever it stands for); whether it's class-side, or a C function | its code; its parameters' names; whether it keeps one |
| what it fails with; `@[noalloc]`, `@[async]`, `@[open]`, `@[runsOn:]`, `@[mutating]`, `@[deferred]`, `@[compiletime]` | its contracts |
| a class's superclass, protocols, `@[open]`, `@[shareable]`, `@[runsOn:]` and reflection level; whether it's abstract, can be copied, or can be made without giving a field; whether it has a private subclass, which a `case` needs an `else` for | its private fields; which messages it overrides; its private messages, unless it's `@[open]` |
| a public field's type, `readable`, `@[weak]`, `@[unowned]` and locks, and whether it has to be given | its first value; the order of a class's fields |
| a record's fields, in order | its alignment and packing |
| an enum's members, what each carries, and what it's stored as | the members' numbers |
| an alias, a type of its own, a range, an opaque handle: which of them it is | what it stands for; a range's bounds |
| a constant's type | its value |
| a generic block's blanks and what it requires of them | the blanks' names |
| the version number | |

- **As written** means by what each name refers to: `Point` and `net.Point` are the same when they name the same type. `int32` and an alias of it aren't, since the alias may be something else on another system.
- **Compile-time code runs,** so `compiler error:` is reported and constants have their values. What needs the code of an imported module can't run, as nothing is compiled: that constant has no value, and no error says so. A type that uses it isn't checked then. `-v` names each file with such code, and which file each module is.
- **Errors about imports** that an ordinary build gives without a code have one here: `sema.importCycle`, modules that import each other in a circle; `sema.badImport`, a file that declares another name than the one imported, or isn't a module. A file that can't be read is `driver.unreadable`.
- **An interface without source** can't be compared, as it writes aliases out: `sema.versionsNotCompared`, a warning at the import.
- **Only hosted programs.** `platform/none/` isn't compared, and `--profile=` can't be given. Neither can options that build, dump or rewrite.
- **A file in a platform folder** can be checked itself, for the systems its folder is for. That doesn't compare it: check a program that imports it.
- **For macOS, without an LLVM that makes arm64 code,** `Target` answers what an M1 has, which every macOS program is compiled for.

`sema::versionDifferences` (`versionCompare.cpp`) compares two analyzed versions and needs no LLVM; `driver/targetCheck.cpp` finds and analyzes them. `tools/check.py` checks the sample modules and `tests/programs/platform/app.bob`. Tests: `TargetCheck.*`.

**Names**
- An imported module's top-level names are used unqualified.
- A unit's own declarations shadow imported ones.
- When two imports declare the same name, unqualified use is `sema.ambiguousName`. Write `a.Point`. That's so for types and constants, in type positions and expressions.
- A module's messages are sent to the module (`geometry quadrantOf: p`). A dotted module name qualifies the same way: `kernel.mm.Page`, `kernel.mm size`.
- Names inside a module's namespaces follow the rules below.

## Namespaces (design §11.5a, 2026-11-30)
```bob
program app, 1.0.0
import io, 1.0;
use io.net;                     # open a namespace
use io.net.http { Request };    # open some of its names
use wire := io.net.tcp;         # name it
{
    namespace geo {
        record Point { x: int32; y: int32; }
        namespace grid { record Cell { p: Point; } }    # sees geo's names
    }
    namespace geo.grid { … }                            # reopened, by its path
}
```
**Declaring**
- `namespace a { … }` or `namespace a.b { … }` at unit level, inside an `interface`/`implementation` section, or inside another namespace. A namespace belongs to its unit: `net` in module `io` is `io.net`. The same path may be opened again anywhere in the unit.
- Inside: classes, records, enums, `type` declarations, constants, `@[threadLocal]` variables, `extends` of a type, `@[compiletime]` blocks and namespaces. A section inside a namespace is `sema.sectionInNamespace`; a `msg` (the unit's own messages), `extends Platform` and a generic block are `sema.invalidNamespace`.
- The same name may be declared in different namespaces of one unit; within one namespace it's `sema.redeclared`, as at unit level.

**Looking a name up.** A plain name is looked for, in order:
1. in the namespace the code is in (its declaration's namespace: a class's messages, a constant's value, a type's fields), then each enclosing namespace, then the unit's top level. The first one wins, so inner names shadow outer ones;
2. among the names a `use … { … }` line chose;
3. among the names `use x;` lines open, together with the imported modules' top-level names.

Two different declarations found at step 2 or 3 are `sema.ambiguousName` (`'Socket' is declared in both 'io.net' and 'io.files'; write 'io.net.Socket' or 'io.files.Socket'`). Nothing in another namespace is found without qualifying or a `use`.

A dotted name `p.q.Name` (in a type or an expression) resolves its prefix, in order, as: a `use` alias (then the rest of the path inside it); a namespace relative to where the code is (innermost first, so `http.Request` inside `net` works); an imported module, the longest name that matches, then a namespace in it. A prefix that resolves but has no such name is `sema.unknownMember` in an expression, and `sema.unknownType` in a type. In an expression the chain is only read this way when its first name isn't a local variable or a field of `self`. A namespace alone isn't a value (`sema.undeclared`, saying it's a namespace).

**`use` lines** follow the imports in the header and apply to the whole unit, not to its imports. The path starts with one of the unit's own namespaces or an imported module (`sema.unknownNamespace` otherwise; when no import provides the path's start it asks "did you mean 'import x'?"). **`import` brings a module in; `use` only shortens names** (D8.3). Each name in a `{ … }` list must be in that namespace (`sema.unknownMember`). Two aliases with one name are `sema.redeclared`. Paths are resolved before any declaration (declaring resolves types), and the names checked once everything is declared.

**What carries the path**
- Symbols: a class's `unitName` is `<unit>.<path>`, so its symbols are `class.io.net.Socket`, `bob.io.net.Socket.describe`, and two `Socket`s in one unit don't clash. Extension messages on a namespaced type put the path in their symbol (`bob.app.ext.net.Socket.isWeb`).
- Reflection: `qualifiedName` is `"io.net.Socket"`, and `Class named:` takes that (a bare name works when only one class has it).
- Interfaces: each exported declaration is written in a `namespace <path> { … }` block, and every reference is fully qualified (`io.net.Socket`). Private namespaces' declarations stay out, as any implementation declaration does.
- The model: `Origin::space` on every declaration; Python's `Class`, `Record` and `Enum` have `namespace`.

**Code inside an imported module** (its interface) sees its own namespaces and the compiled unit's top level (where built-ins such as `IoError` are made), as before; interfaces qualify everything else.

**Not yet:** opening a namespace for one message or block, and re-exporting another module's names.

**Across the boundary**
- Imported classes, records, enums, named types, constants, protocols and module messages work as if declared locally.
- Calls to imported code are direct, vtable or protocol sends, exactly as within a module. The interface gives the class hierarchy and the vtable order.
- Imported objects can be placed on the stack when the interface's escape summaries allow it.
- Compile-time code can call imported messages and build imported objects; the JIT loads the imported libraries.
- **C imports** (`@[extern: "C"]` without a body) resolve against the runtime and the imported modules' libraries, which include their objects.
  - One that only the final link supplies (an `.obj` or `.lib` given to `bobc`) stands in as a stub. The JIT compiles the whole unit, so a constant in a unit that imports such a function still works.
  - Calling the stub at compile time stops the evaluation: "couldn't run constant 'X': it trapped: a call to a C function that only the final program links in ('f' comes from an object or library linked into the final program, so compile-time code can't call it)" (trap reason `linkedLater`).
- **An imported bob DLL's code** (symbols `bob.M.…` and `class.M.…`) isn't loaded into the JIT: it runs against `bobrt.dll`, not the compiler's runtime. Its symbols stand in as the same stubs, so a program that calls into the DLL can still evaluate its constants (including the DLL's own imported constants); compile-time code that calls the DLL stops with `linkedLater`.
- A concrete class can't inherit an imported concrete class (`sema.closedClass`) unless it's `@[open]` (see "Open classes"), but it can implement an imported protocol.
- `extends` on an imported class adds directly called messages; see Extensions.
- Symbols carry their unit (`bob.geometry.Square.area`, `class.geometry.Square`).
- Selectors are emitted once per module and merged by the linker, so protocol sends work across modules.

**Import libraries** (phase 12, design §6.9)
- `@[links: "user32, gdi32"] module win32, 1.0.0` (on any unit) names the DLLs' import libraries its C imports need. Names are separated by commas or spaces, with no directory or `.lib` (`sema.invalidAttribute`).
- **A `.def` input** (`bobc win32.bob user32.def`) is a module-definition file, as `bobimport` writes. `bobc` makes `user32.lib` from it, in process with LLVM's COFF writer (what `llvm-dlltool -d` does), next to the output. A program links it; a module adds `user32` to its links.
- **Finding a link `N`**, for the unit's own links:
  1. a library made from a `.def` input this run;
  2. `N.def` next to the source, made into `N.lib` next to the output each build;
  3. `N.lib` in the source directory or a `--module-path=` directory;
  4. `N.lib` in `--sdk-lib-path=` or the newest Windows SDK's `um\x64`.

  Missing everywhere is an error that lists where it looked. A module checks (and makes) its links but doesn't link them.
  For `--target=macos` there are no `.def` files: it's `libN.tbd`, `libN.dylib` or `libN.a` in the folders of 3, then `libN.tbd` in `--sdk-lib-path=` or the macOS SDK. Only a program looks.
  For `--target=linux` it's `libN.so`, then `libN.a`, in the folders of 3, then in `--sdk-lib-path=`, then in the system's own library folders when `bobc` runs on Linux. Only a program looks, and there are no `.def` files.
  - A program records a `.so` by its run-time name (`libz.so.1`), or by its file's name if it has none. When it starts, that's looked for in `LD_LIBRARY_PATH`, beside the program (`$ORIGIN`), then in the system's folders.
  - A `.so` that is a linker script is followed: what it names is looked for beside it.
  - Of libc, bob's stub has only what the runtime uses. An archive that calls more, such as `malloc`, needs `@[links: "c"]` too, with a copy of the target's `libc.so.6` named `libc.so` in one of those folders. A `.so` doesn't need it.
- **Interfaces** keep a module's links (`@[interface: "…", links: "user32 gdi32"]`). A program links every imported module's libraries, looked for in the module's own directory first (where its build made them), then as above.
- So a generated binding builds in two steps: `bobc win32.bob` makes the import libraries from the `.def` files beside it, and `bobc hello.bob`, which imports `win32`, links them unasked.

## Pointers and slices (phase 9a, design §6.5)
**Types**
- `pointer to: T` points at exactly one `T` and is never null. `volatilePointer to: T` is the same, except every access through it is volatile. `[pointer to: T]?` is the nullable pointer: one word, with nil as address 0, unwrapped with `ifNil:`/`ifNotNil:` like any optional.
- `slice of: T` is `{pointer, count}`: a bounds-checked view of `count` `T`s. It doesn't own the memory.
- What a pointer or slice points at must be plain data: integers, reals, `bool`, `char`, enums, subranges, records, fixed arrays of those, bitmask sets, vectors, pointers and optional pointers, C function pointers, opaque handles, ports, and payload enums whose members carry only such types (`isPointee`). A tuple isn't one, nor any other optional. Anything reference counted (objects, strings, containers, blocks, `Class`) is `sema.invalidPointee`, so nothing reached through a pointer needs ARC.
- Pointers and slices are plain values: never retained, copied freely, held in locals, class fields, containers, parameters and results.
- A pointer has no default:
  - A local needs a value (`sema.uninitializedReference`).
  - A class field without one is required.
  - A record field, or a fixed-array element, must be the optional `[pointer to: T]?` (`sema.invalidElementType`), because records and fixed arrays start zero-filled.
  - A slice defaults to empty.
- Pointers compare by identity with `=`/`<>`. An optional pointer compares with nil, and a non-optional one can't (`sema.typeMismatch`: "is never nil"). A `pointer` and a `volatilePointer` don't compare with each other.
- Interfaces spell them as written (`(p: pointer to: uint32)`, `volatilePointer to: dev.Regs`). Brackets group one only inside another type or before `?` (`[pointer to: uint32]?`), like any type message (grammar.md, "Brackets in types").

**Unsafe regions**
- The contextual keyword `unsafe` marks a message (`unsafe msg …`, after any attributes: `@[noalloc] unsafe msg …`), a statement group (`unsafe { … }`) or a parenthesised expression (`unsafe (p contents)`, with attributes `@[overflow: wrap] unsafe (…)`). It's a keyword only directly before `msg`, `{` or `(`; anywhere else `unsafe` is an ordinary name. Blocks written inside a region are inside it too, C function pointer blocks included. There's no module-level unsafe. `unsafe { … }` is a statement; for a value write `unsafe ( … )` (`parse.unsafeBlockValue`, when a message is sent to one: `unsafe { … } value;`). After `:=` the word isn't the keyword, so `p := unsafe { … };` is an ordinary parse error.
- The old attribute `@[unsafe]` is a migration error (`parse.unsafeAttribute`) whose fix-it moves it to the keyword (`@[noalloc, unsafe] msg` → `@[noalloc] unsafe msg`); the construct is still treated as unsafe, so nothing else is reported. `bobc --fix` applies it, even though it's a parse error.
- These need one (`sema.unsafeRequired`):
  - making a pointer: `address`, `asPointer`, `asPointer:`;
  - reaching memory through one: `contents`, `contents :=`, `p.x`;
  - pointer arithmetic: `advancedBy:`;
  - making a slice: `slice:`.
- Everything else works in ordinary code: holding, passing and comparing pointers, `asUIntPtr`, and every slice operation.

**Messages**

| Message | Result | Notes |
|---|---|---|
| `x address` | `pointer to: T` | `x` must be a variable, a field of a record variable (`f.hdr address`), or a place reached through a pointer (`p.x address`, which keeps the pointer's volatility). See the rules below |
| `p contents` / `p contents := v` | `T` / — | One load or store of the whole `T`, at `T`'s alignment; volatile through a `volatilePointer`. The old `p contents: v` is `sema.setterSyntax` |
| `p.x`, `p.a.b`, `p.x := v` | the field | Reaches only that field (a GEP into the record, never a load of the whole record), at the field's alignment (1 inside `@[packed]` records); volatile through a `volatilePointer` |
| `p advancedBy: n` | same pointer type | `n` elements (`int64`), like C's `p + n` |
| `n asPointer` | the context's pointer type | `n` is a `uintptr` (`uint64`; an integer literal is one). Traps (`invalid pointer`) when `n` is misaligned for the target, or 0 into a non-optional pointer. Into an optional pointer, 0 is nil. Without a pointer type from context: `sema.pointerNeedsType` |
| `p asPointer` / `p asPointer: T` | context's / `pointer to: T` | Reinterpret. Traps when the target needs more alignment than `p` has. A `volatilePointer` only becomes another `volatilePointer` (`asPointer:` keeps it volatile) |
| `p asUIntPtr` | `uint64` | The address |
| `p slice: n` | `slice of: T` | Traps (`value out of range`) on a negative count. Not from a `volatilePointer`: a slice reads with ordinary loads |
| `s count`, `s isEmpty` | `int64`, `bool` | |
| `s at: i`, `s at: i put: v`, `s swap: i with: j` | `T` / — / — | Bounds-checked (`index out of range`) |
| `s sort`, `s sort: before` | — | See [Sorting](#sorting-arrays-p33-05) |
| `for x in s { }` | | Each element in order |

**Rules for `address`** (all compile errors)
- A read-only variable (a parameter, a loop variable) has no address (`sema.invalidAddress`). Copy it into a variable first.
- An object's fields have no address, because ARC could free the object while the pointer lives (`sema.invalidAddress`).
- A field of a `@[packed]` record has no address, because it may be unaligned (`sema.packedAddress`).
- A pointer to a variable can't outlive the variable's frame (`sema.pointerEscapes`, found by the escape analysis):
  - It, or anything derived from it with `advancedBy:`, `asPointer`, `asPointer:` or `slice:`, can't be returned, stored into a field, container, pointer or slice, captured by a block that outlives the frame, assigned to a variable of another function, or passed to a parameter that its message keeps.
  - Passing it to a parameter that isn't kept is fine (`self bump: x address`).
  - Pointers loaded from memory (`m contents`) or made from integers aren't tied to a frame.

**Code generation**
- A pointer is an LLVM `ptr`. An optional pointer is the same `ptr`, with null for nil. A slice is `{ ptr, i64 }`.
- Volatile accesses are LLVM `load volatile` / `store volatile` of exactly the accessed type, so the optimizer never removes, merges, splits or repeats them.

## Alignment (phase 9b)
- **Forms:** `@[align: n]` takes an integer literal `n`, a power of two from 1 to 4096 (one page); anything else is `sema.invalidAttribute`. A compile-time expression (`@[align: T meta size]`) isn't accepted yet. It raises alignment and never lowers it: use `@[packed]` for that.
  - **On a record** (`@[align: 64] record Line { … }`): the record's alignment is at least `n`, and its size rounds up to a multiple of it, so array elements stay aligned.
  - **On a record field** (`@[align: 16] b: uint32;`): that field's offset is a multiple of `n`, and the record's alignment is at least `n`.
  - **On a variable** (`@[align: 4096] buffer: array of: uint8 by: [0 to: 4095];`): the variable's storage is aligned to `n`. Only plain data, the kinds a pointer may point at, can be aligned this way (`sema.invalidAttribute`).
- **Not with `@[packed]` yet:** `@[packed]` together with `@[align:]`, on the record or on a field, is `sema.invalidAttribute`.
- **Layout:** C rules (each field at its alignment, the size rounded up to the record's), the same as `alignas` in C11. `meta size` and `meta alignment` report the result. Interfaces write the attributes back (`@[align: 64] record Line { a: uint8; @[align: 16] b: uint32; }`).
- **Where it can be honoured:** variables, record fields, fixed arrays, parameters, results and memory reached through pointers can hold any alignment. The stack frame is realigned when needed. Heap storage is only 16-byte aligned, so a type needing more than 16 is `sema.alignTooLarge` in these places:
  - a class field;
  - an element of an `array`, `dictionary` or `hashtable`;
  - a variable a heap closure keeps a copy of, or one a box shares between a frame and its closures.

  A vector's own alignment doesn't count here (`heapAlignmentOf`): it's LLVM's preference, not something the code relies on (see [Vectors](#vectors-p12-23-design-610)).
- **Known gap:** container elements start 40 bytes into their buffer (`abi::arrayDataOffset`), so they're only 8-byte aligned, and an `@[align: 16]` record in an `array` isn't 16-byte aligned. Nothing faults, since no access claims more than 8 (below), but the address isn't what the attribute asks for.
- **Accesses claim at most 8 bytes:** after generating a module, and again after optimizing it, every non-atomic load, store, `memcpy` and `memset` that claims more than 8-byte alignment is lowered to 8 (`codegen::capMemoryAlignment`). Layouts keep LLVM's offsets; only the promise each access makes changes, so the backend never picks an aligned move (`movapd`, or an SSE operand folded into `addpd`) for memory that may not be aligned. Unaligned moves cost the same as aligned ones on aligned data.
- **Code generation:** an aligned record's LLVM struct gets a zero-size `[0 x <n x i8>]` member. It goes before an aligned field, and at the end for the record's own alignment. LLVM aligns a vector to its size, so the LLVM layout is the C layout. `Layout.MatchesTheCodeGenerator` checks it up to 4096. Fields map to LLVM elements through `recordSlot`.

## The core
`src/core/scalar.bob` declares the messages of the scalar types in bob, and `src/core/containers.bob` [sorting](#sorting-arrays-p33-05). The rest of this section is about the first. It's compiled into `bobc` and `bob::tooling`, and every analysis reads it before the unit. Nothing imports it, and no interface depends on it. It holds (P29-01, P29-03, P29-04):
- **Integers:** the operators, `abs`, `hash`, `negated` (signed ones only), `min:`, `max:`, `wrapAdd:` and its family, `incr`/`decr`, the conversions, and `seconds` and the other durations.
- **Reals:** the operators (no `%`), `abs`, `negated`, `sqrt`, `min:`, `max:`, `incr`/`decr` and the conversions.
- **`bool`:** `and`, `or`, `xor`, `=`, `<>`, `hash` and `isFalse`. **`char`:** the comparisons, `hash`, `value`, `asString` and the class side's `fromValue:`.
- **Still the compiler's own**, because bob can't write their types or they are really control flow: pointers, ports, `asPointer`, `asPort`, `to:do:`, `timesRepeat:` and `printString`. So are the messages of enums, distinct types and subranges themselves (`value`, `succ`, …).
```bob
extends int32 {
    @[intrinsic: "int.add"] msg + (other: int32) -> int32;
    msg min: (other: int32) -> int32 {
        if self < other {
            return self;
        }
        return other;
    }
    …
}
```
- **`@[intrinsic: "…"]`** names the compiler's own code for a message, which then has no body (the table is in `analyzerCore.cpp`). Only the core can use it (`sema.coreOnly`).
- **Bodies** are for messages that don't depend on the sender's overflow mode: `min:`, `max:` and `isFalse`. Such a send is a `SendKind::coreCall`. Each module that uses one gets its own private copy, which is always inlined at `-O1` and above; at `-O0` it's a call. The copies have no debug info, since their source isn't the user's. The core's bodies only send intrinsics, so the checks of effects (`@[noalloc]`, contracts, interrupts) don't look inside them.
- **Every type is written out.** The test `Core.TypesOfAKindDeclareTheSameMessages` keeps the integers alike, and the two reals.
- **Lookup comes after conversions.** Operands are first brought to one type, as before (`int32 + int64` widens). Then the message is looked up in that type's declarations. A subrange uses its base type's. A distinct type does too, and where the base answers itself, it answers the distinct type; a conversion answers the type it names, and `hash` a `uint64`. The durations are only for plain integers, not subranges or distinct types, and `and`, `or`, `xor`, `shl` and `shr` aren't for subranges. `coreResult` has these rules, and `Core.EveryMessageCanBeSent` checks that the analyzer keeps them. The amount of `shl` and `shr` can be any integer type.
- **The overflow mode** of `+`, `-`, `*`, `shl`, `negated`, `abs`, `incr` and `decr` is the one in force where the send is written.
- **It can't be changed.** Programs add messages to these types with `extends`, but can't replace one (`sema.extensionClash`), and operators can't be added (`sema.cannotExtend`). A class can't declare `and`, `or`, `xor`, `shl` or `shr` (`sema.reservedSelector`), because they work on integers and bools only.
- **Cost:** about 2 ms for each unit, on a 16 ms compile of a small program. There's no cache.
- **In tools:** `SendInfo::core` is the declaration a send uses, and `SemanticModel::coreMessagesOf(type, classSide)` lists what a type understands. Go-to-definition, hover, completion and the Python module use them. The core is no file, so its path is `bob:core/scalar.bob` ([tooling.md](tooling.md#the-core)). The parsed core is shared by every analysis in a process. Errors never point into it.
- `sema.badCore` means that the core itself is wrong. Only someone changing it can see that.

### Sorting arrays (P33-05)
`src/core/containers.bob` declares two messages in bob, for arrays, fixed arrays and slices (the last two since P33-06). The compiler still has their other messages built in.
```bob
numbers sort;                                    # the smallest first; T needs '<'
jobs sort: { [a, b] return a rank < b rank; };   # any T: the block says whether 'a' goes before 'b'
weekdays sort;                                   # a fixed array, by any index type: the smallest gets the first index
(p slice: 100) sort;                             # a slice: sorts the memory it's a view of
```
- **Both sort in place and answer nothing**, so an array or fixed array they're sent to has to be something that can change, as for any `@[mutating]` message (`sema.notAssignable`). A slice needn't be, since it's written through, as by `at:put:`; so a slice that's a parameter can be sorted, and a contract can't sort one (`sema.contractChanges`). An array that shares its elements is copied first, as by any write.
- **They aren't stable:** elements that compare equal may change places.
- **Without `<`**, `sort` is `sema.genericRequirement`, and the error suggests `sort:`. A class has `<` if it declares one; a record can't.
- **Time:** at most about `n log n` comparisons whatever the input (introsort: a quicksort that hands over to a heap sort when it divides badly). Nothing is allocated, except the copy of a shared array. `@[noalloc]` code can sort slices, and fixed arrays of plain data. It can't sort an array, which might be copied, or a fixed array of references.
- **A block that contradicts itself** (random answers, say) gives some order or traps with index out of range. It never reads outside the array. `<=` in place of `<` still ends in order. With NaNs in an array of reals, the order says nothing, but no element is lost.
- **A block that uses the array being sorted** finds its variable empty: `count` is 0 and `at:` traps. If the block puts anything there, the program traps when the sort ends (`changed an array while it was being sorted`), because it would be lost. A fixed array or a slice has no such moment: the block sees the elements as far as they're sorted, and what it writes there stays.
- **Not for** the other containers, which have no order to change.
- **How it's built:** the file has generic blocks (`generic [T: type] { extends array of: T { … } }`), and every analysis declares them as it does an imported module's (`Analyzer::loadContainers`). A unit makes its own copy of the code for each element type it sorts, when it first does. So these sends are `extensionCall`s, and they count as filled-in generics for `--explain-generics`.
- **What its `implementation` section declares is hidden:** those selectors get the prefix `core.`, which no program can write (`hideImplementation`). A program can't send them, and may use the same names on arrays itself. Errors don't mention them either.
- **They can't be replaced.** An `extends array of: T` that declares `sort` or `sort:` is `sema.extensionClash`. Programs can't extend fixed arrays or slices at all.
- **One sort does all three.** The algorithm is written for `slice of: T`. A fixed array sorts a slice of its own elements. An array is first taken out of its variable, with a copy of its elements if it shares them (`detached`), then a slice of it is sorted, and it's put back (`reattach:`). So the memory can't move or be freed while the slice is in use. These helpers are hidden intrinsics of the core (`array.detach`, `array.elements`, `array.reattach`). Only in the core can a slice hold references; a program still gets `sema.invalidPointee`.
- **The sort is there twice**, for `<` and for a block. Calling a block for each comparison costs more, above all for strings, which are retained for each call because the block might let go of them. `Core.BothSortsAreAlike` keeps the two alike.
- **In tools** its path is `bob:core/containers.bob`. Like the rest of the core it has no debug info, so a debugger steps over a sort. A breakpoint in its block works.

## Built-in messages
What the compiler itself gives a type, beyond the core, is one table, `src/semantic/builtinMessages.cpp`: type, class or instance side,
selector, parameter types and result, plus whether it needs `unsafe` and whether it's only for hosted or freestanding
programs.
- **Read by:** the "it understands …" part of `sema.unknownMessage`, `Cpu`'s checks (types and `unsafe` included), `Target`'s, the
  `sema.extensionClash` check, and `bob::tooling`'s `complete`.
- **Not read by** the other checks: most answer a type that depends on the receiver or on the arguments. They stay in the
  `analyzer*.cpp` file of their type. `BuiltinMessages.TheAnalyzerAcceptsEveryOne` sends every message in the table to a
  receiver of its type, so a row the analyzer refuses fails the tests. A new built-in message needs a row; nothing
  notices a missing one. The core's messages have no row (`Core.TheBuiltinTableDoesNotRepeatIt`); `complete` and
  `sema.extensionClash` ask the core as well.
- **Not in it:** `meta` and `address`, which every value has, a class's `class`, `copy`, `isOnStack`, `supports:`, `new` and
  accessors, an enum's members, and selectors that are only recognized to say what to write instead (`ifTrue:`, a string's
  `size`).

## Vectors (P12-23, design §6.10)
- **Types:** `real64x2` (128 bits), `real64x4` (256), `real32x4` (128), `real32x8` (256): `TypeKind::vector` with the lane type in `inner` and the lane count in `count`. Value types, plain data (a pointer may point at one), zero by default. LLVM `<n x double>` / `<n x float>`. They align to their size in records (C and LLVM layout), but heap storage needs only 8 (see [Alignment](#alignment-phase-9b)). Not C types, not embeddable, not extensible yet.
- **Making one:** `T all: s` (every lane), `real64x2 x: a y: b`, `real64x4 x: … y: … z: … w: …` and `real32x4 x:y:z:w:`, `T low: h high: h` for the 256-bit ones from two halves. Arguments are the lane type (halves: the 128-bit vector of the same lane type); another selector is `sema.unknownMessage`, listing the ones there are.
- **Arithmetic:** `+ - * /` element-wise. The other operand is the same vector, or a scalar the lane type takes (`canWiden`), which goes to every lane: `v * 2.0`, `0.5 * v`, `dt / v`. A literal next to a vector is typed as a lane (`f * 0.5` on a `real32x4` is `real32`). Anything else is `sema.typeMismatch` (a `real64x2` with a `real64x4`, or a `real64` with a `real32x4`: convert one first). `%`, comparisons and the bitwise operators aren't defined on vectors (no masks yet).
- **Unary:** `negated`, `abs`, `sqrt` (element-wise, sends `negate`/`absolute`/`squareRoot`), `sum` (the lanes added in order, `llvm.vector.reduce.fadd`), `reciprocalSqrtEstimate`, `low` and `high` (the halves of a 256-bit vector), `x y z w` (a lane; only as many as there are), and conversions `asReal64x4`, `asReal32x4`, `asReal64x2`… between vectors with the same lane count (`SendKind::conversion`; real64 lanes to real32 round).
- **`reciprocalSqrtEstimate`:** SSE's `rsqrtps` (on arm64 `frsqrte` and one `frsqrts` step, at least as exact), four real32 lanes at a time (real64 lanes go through real32, as the benchmarks game's n-body does; a two-lane vector is padded with ones). About 12 bits; refine it with Newton steps, `r := r * 1.5 - x * 0.5 * r * (r * r)`.
- **Keyword:** `v at: i` (an integer lane; a literal past the last lane is `sema.literalOutOfRange`, a computed one traps with index out of range), `v min: w`, `v max: w` (element-wise, the same vector type).
- **Sends:** the vector-only messages are `SendKind::vectorOperation` with the selector in `op` and the vector in `operandType`; arithmetic, `negated`, `abs`, `sqrt`, `min:`, `max:` and conversions reuse the scalar kinds with a vector `operandType`.
- **Target CPU:** `bobc --cpu=baseline` (default: x86-64, SSE2), `v2` (x86-64-v2: SSE4.2, POPCNT), `v3` (x86-64-v3: AVX2, FMA, BMI), `v4` (x86-64-v4: AVX-512) or `native` (the build machine's CPU and features). It sets LLVM's target CPU, so it changes the instructions chosen for all code, not only vectors; results are the same. A program built for `v3` won't start on a CPU without AVX2. For `--target=macos`, which is arm64, `baseline` is an Apple M1, `v2` to `v4` are errors, and `native` needs `bobc` to run on arm64 too (as it needs x86-64 for the other targets).
- **Not yet:** integer vectors, comparisons and masks, shuffles, `at:put:` (build a new vector), `printString` and interpolation, vectors in C signatures, and run-time CPU dispatch.

## Unions (phase 12, design §6.9 step 3)
A `@[union] record` is C's union: every field starts at offset 0, so the fields are different views of the same bytes.
```bob
record Parts { low: uint32; high: int32; }
@[union] record Quad { parts: Parts; whole: int64; }       # LARGE_INTEGER

q: Quad;                                  # zeroed, like every record
q.whole := 0x0000000500000007;
q.parts.high := -1;                       # writing a field needs no unsafe
x := unsafe (q.parts.low);                # reading one does
r := Quad whole: 42;                      # created from one field, the rest zero
```
- **Fields** are plain data, as in every record. So reading the wrong one gives meaningless bits but can't break memory safety: no reference count, no pointer the program trusts.
- **Reading a field needs unsafe** (`sema.unsafeRequired`): `u.f`, including as the receiver of a further access (`u.parts.low`, `u.bytes at: 0`), because it reinterprets bytes another field may have written.
- **Writing needs no unsafe**, at any depth (`u.whole := 5`, `u.parts.high := -1`): the target of `:=` is only stored to. Reading on the right (`u.a := u.a + 1`) still needs unsafe.
- **Creating one:** `U field: value` names exactly one field; the rest of the bytes are zero. Any other selector is `sema.unknownMessage`, which shows the form. `U meta size` and `meta alignment` work as for records.
- **Layout:** the size is the largest field's, rounded up to the largest alignment. `@[align: n]` on the union raises its alignment (`@[union, align: 16]`).
- **Not allowed** (each is `sema.invalidAttribute` unless noted):
  - `@[packed]`, and `@[align:]` on a field;
  - no fields;
  - `inherits`, either way (`sema.invalidBase`); embed the union as a field instead;
  - `extends` on it (`sema.cannotExtend`), since its messages would read its fields;
  - a compile-time constant of it, or of a record that holds one (`sema.notEmbeddable`): its bytes have no one meaning to write down.
- **Everything else** works as for records: passing and returning by value, fields of records, optionals, fixed arrays, pointers (`p.whole` through a pointer is unsafe anyway), C functions (an 8-byte union travels as an integer, a larger one by reference).
- **Interfaces** write `@[union]` back (`@[union, align: 8] record Word { … }`). `bobimport` binds C unions this way (docs/bobimport.md).
- **Code generation:** the LLVM struct is integers of the union's size and alignment, plus the alignment marker past 8. A field's own type may have padding, whose bytes a copy by value would lose. Every field is reached at offset 0 through the union's address. A field read from a union value goes through a stack copy, and the constructor stores zero and then the one field.

## Bit-fields (phase 12, design §6.9 step 6)
`@[bits: n]` on a record field makes it a bit-field n bits wide, as C's `unsigned ready : 3;` is. The field's type is the storage unit the bits live in.
```bob
record Flags {
    @[bits: 3] ready: uint32;     # bits 0-2: 0..7
    @[bits: 7] count: uint32;     # bits 3-9
    @[bits: 2] mode: uint32;      # bits 10-11; all three in one uint32, so Flags is 4 bytes
}
f.ready := 5;                     # replaces only those 3 bits
x := f.count;                     # a uint32, 0..127
```
- **Types and widths:** the type is an integer and `n` goes from 1 to its width (`sema.invalidAttribute` otherwise). Signed fields hold `-2^(n-1)` to `2^(n-1) - 1` and sign-extend when read.
- **Layout, MSVC's rules** (what Windows headers assume): a bit-field shares the previous field's unit when that one is also a bit-field, both types are the same size, and the bits still fit. Otherwise it opens a unit of its own type at that type's alignment. Bits fill a unit from the lowest up. An ordinary field ends the unit. In a `@[packed]` record, units are packed like any field. The rules are the same on every system, so for Linux and macOS a record with bit-fields can't be in a C signature ("ABI").
- **Reading** gives the field's type. **Writing** replaces only its bits and leaves its neighbours alone. A literal that doesn't fit is `sema.literalOutOfRange` ("'ready' is a 3-bit field, so it holds 0 to 7"); any other value that doesn't fit traps with `integerOverflow`. That holds whatever the overflow mode, since an assignment isn't arithmetic, so mask the value (`and 7`) to keep only its low bits.
- **Constructors** (`Flags ready: 5 count: 100 mode: 2`), constants and compile-time values work as for other records.
- **Not allowed:** `x address` on a bit-field (`sema.bitFieldAddress`: it's part of a byte); bit-fields in a `@[union]`; `@[bits:]` with `@[align:]`.
- Interfaces write `@[bits: n]` back, the DLL header writes `T name : n;`, and bobimport binds C bit-fields this way after checking clang's bit offsets.
- **Code generation:** each unit is one integer member of the LLVM struct, and its bit-fields share that slot (`FieldInfo::bitOffset`, `continuesUnit`). A read shifts the field to the top and back down; a write loads the unit, masks, ORs and stores, volatile through a volatile pointer.

## C functions (phase 9c, design §6.6)
**Declaring**
- `@[extern: "C"] msg name: (a: T) b: (U) -> R;` (no body) imports the C function `name`, the first keyword. `@[symbol: "X"]` gives another symbol. It's class-side wherever it's declared: in a class, or at unit level.
- The same declaration with a body exports it: the message keeps its bob symbol for bob callers and is also defined as `name` with the C ABI.
- Anything but `"C"` in `@[extern:]` is `sema.invalidAttribute`, and so are `@[symbol:]` and `@[variadic:]` without `@[extern:]`, and an empty `@[symbol: ""]`. An extern message can't be in a protocol, be `@[compiletime]`, have an operator selector, or be `main` (`sema.invalidExtern`).
- Parameters and the result must be C types (`sema.notCType`): integers, reals, `bool`, `char`, enums, records and payload enums (all plain data), pointers, ports, `cFunction`s, opaque handles, and optionals of pointers, `cFunction`s and handles. The message explains what to do with a slice, a tuple, a reference-counted value or another optional.

**Variadic C functions (design §6.9 step 6)**
- `@[extern: "C", variadic: n]` on an import calls a C variadic function: its first `n` parameters are the C function's fixed ones, and the rest are passed as its variadic arguments. Each binding declares the arguments one use passes, so several can share a C symbol through `@[symbol:]`:
  ```bob
  @[extern: "C", variadic: 2] msg sprintf: (buffer: pointer to: uint8) format: (string) n: (int32) x: (real64) -> int32;
  @[extern: "C", symbol: "sprintf", variadic: 2] msg sprintfText: (buffer: pointer to: uint8) format: (string) s: (string) -> int32;
  ```
- **C's default promotions** apply to the variadic arguments: integers narrower than 32 bits (and `bool`) widen to `int`, sign-extended when signed; `real32` becomes `double`. On Windows x64 a variadic real also goes in the matching integer register, which LLVM's varargs call does.
- Strings convert as for any import argument, in the message's encoding.
- `n` runs from 0 to the parameter count (`sema.invalidAttribute` otherwise). Only imports can be variadic: a message with a body can't take variadic arguments. Interfaces keep `variadic: n`.
- bobimport doesn't bind variadic functions, since the arguments differ per call; its note shows the binding form.

**DLLs with C exports (`bobc --dll`, design §6.9)**
- `bobc --dll mathlib.bob` builds a `lib` or `module` unit as `mathlib.dll`, exporting each of its own `@[extern: "C"]` messages that has a body, under its C name. It also writes `mathlib.lib`, the import library to link C code against, and `mathlib.h`. A program unit, or a unit with no such message, is an error; `--dll` doesn't combine with `-c` or a freestanding profile. No `.bobi` is written: bob code imports a bob DLL instead (below). For `--target=linux`, `--dll` isn't built yet (roadmap LX-21).
- **The header** (`sema::writeCHeader`) declares each export as `MATHLIB_API R name(params);` (`MATHLIB_API` defaults to `__declspec(dllimport)`) and, before them, the C types they use, laid out as bob lays them out:
  - integers as `intN_t`/`uintN_t`, `bool`, `char` as `uint32_t`, `real32`/`real64` as `float`/`double`;
  - an enum as its storage type plus `enum { Mode_add = 0, … }`;
  - a payload enum as `typedef struct Shape { uint8_t tag; union { Point point; … } payload; } Shape;` plus `enum { Shape_none = 0, … }` of its tags;
  - records as `typedef struct`, `@[union]` ones as `typedef union`, `@[packed]` inside `#pragma pack(push, 1)`, and `@[align: n]` as `BOB_ALIGN(n)` (`_Alignas`/`alignas`) on the first or the aligned member;
  - fixed arrays as C arrays, pointers as `T*`, optional pointers and handles the same, opaque handles as `void*` typedefs, `cFunction`s as function-pointer typedefs (the bob type's name when it has one);
  - distinct named types as typedefs; C keywords used as names get a trailing `_`.
- **The runtime is linked into the DLL**, entered at `bobDllMain` (it sets up output on attach). The DLL has its own heap, classes and leak-free rules; only C types cross the boundary, so nothing bob-managed is shared. A trap inside it ends the host process with exit code 101, as in a program. Leaks aren't reported (the process outlives the DLL's own view of it).
- `Modules.DllWithCExports` checks the header with clang (`_Static_assert` on the layouts) and calls the exports from the test process.

**bob DLLs (`bobc --dll=bob`, design §6.9)**
A bob DLL is a `lib` or `module` other bob code uses with everything bob has (objects, strings, containers, protocols, blocks), not only C types. It shares one runtime with the program, `bobrt.dll`, so there is one heap, one class registry, one set of threads and one leak report.
- **Building one:** `bobc --dll=bob api.bob` writes `api.dll`, its import library `api.lib`, `api.bobi` (its interface, with `dll: "api.dll"` in the header) and `api.h` for any C exports. `bobc --make` keeps it a DLL when it builds it again (docs/building.md "Make mode"). It links `bobrt.dll`'s import library (`bobrtShared.lib`) and `bobrtImage.lib`: each image's own `mem*`, `_fltused` and `__chkstk`.
- **Two ways to use one:**
  - **Linked at build time:** `import api;` as for any module. The program links `api.lib` and loads `api.dll` when it starts.
  - **Loaded at run time** (plugins): `plugin := Library load: "doubler.dll"` (a failing send: `IoError`, `notFound` when the file or a DLL it needs is missing). Then `plugin classesImplementing: Plugin` answers an `array of: Class` of the DLL's `@[reflect: invoke]` classes that conform to the protocol, and `c new` makes one (checked against the type the context expects, as always). `Class named:` finds a loaded DLL's classes too. Loading acts through reflection, so main needs its `Reflector` (`sema.reflectorRequired`). `Library` is a built-in, like `File`.
    - **Where a DLL is looked for** (P33-07), by one rule on Windows and macOS: a bare name, one without a folder, is a DLL in the program's own folder or in the system's, in that order, and nothing else is tried: not the current folder, and not the folders in `PATH` or `DYLD_LIBRARY_PATH`. For a DLL anywhere else, give a path. A full path is best.
      - **On Windows** a bare name has no `\`, `/` or `:`, and the system's folder is its system directory. The DLLs it needs are looked for in the same two places. A relative path (`.\plugin.dll`, `plugins\doubler.dll`) is looked for as Windows does it, from the program's directory first, then from the current one and the directories in `PATH`. What a DLL given by path needs is also found Windows' way. `.dll` is added to a name without an extension. A name that is loaded already answers the loaded one.
      - **On macOS** a bare name has no `/`, and the system's folders are `/usr/lib` and `/System/Library/Frameworks`, where `CoreFoundation` is the library of `CoreFoundation.framework`. The program's own folder is the one its file is in, also when a symbolic link started it. bob looks itself, and gives `dlopen` the full path. Nothing is added to a name. A name that's in neither place answers the one of that name that is loaded already, if any. A relative path starts from the current folder.
      - **What a library needs on macOS** is found by the names it was linked with. Those of bob libraries are `@rpath/…`, beside the library or the program. But a C library may have been built with a relative name (`libdep.dylib`, as clang gives it without `-install_name`), and dyld looks for that in the current folder. Give such a library a name that starts with `@rpath/`, or a full path (`install_name_tool -id`), before linking with it.
      - **`DYLD_LIBRARY_PATH` can still replace a library on macOS** that bob has found: dyld prefers one of the same name in those folders even to a full path. bob can't change that. The person who starts the program sets the variable, like `LD_PRELOAD` on Linux.
- **Who shares the runtime:** a bob DLL, and any hosted program that imports one (directly or not) or uses `Library`. Everything else links the static runtime as before. `bobc` copies `bobrt.dll`, and the imported bob DLLs, next to the image it writes. A freestanding image can't share `bobrt.dll` or import a bob DLL at build time; it loads DLLs itself (below).
- **Loaded by a freestanding program** (P12-20): with no file system, `Library load:` is `sema.platformHosted`. Instead, `library := Library loadImage: bytes` takes the DLL file's bytes as a `slice of: uint8` (for example `(p slice: n)` over memory a boot loader filled). It's the same failing send, answers the same `Library`, and `classesImplementing:` and `Class named:` work as hosted. In a hosted program `loadImage:` is `sema.platformHosted`. The DLL is an ordinary `bobc --dll=bob` file: the same file a Windows program loads.
  - **The program is the runtime the DLL shares.** The freestanding runtime maps the image into pages from the `allocatePages:` hook, applies its base relocations (`DIR64` only), and fills its import table: imports from `bobrt.dll` from the runtime functions in `src/runtime/core/runtimeExports.inc`, imports from another bob DLL from that DLL's exports, provided it was loaded first. Then it calls the DLL's entry, which registers its classes. The DLL's objects and strings live on the program's heap, its `Console` output goes to the `write:` hook, and a trap in it goes to the `halt:` hook.
  - **Fails with** `IoError notFound` when an import names a DLL not loaded yet or a symbol nobody exports, and `other` when the bytes aren't an x64 PE image the loader handles: a TLS directory, imports by ordinal, forwarded exports, other relocation kinds, or more than 64 loaded DLLs.
  - The loader and its table link into the image only when it uses `loadImage:`, so other freestanding images stay small. The loaded pages are never freed and get no page protection; the program decides what its page tables allow.
  - `runtimeExports.inc` is also the hosted JIT's table (`hosted::runtimeSymbols()`). Every runtime name codegen uses must be in it (`RuntimeExports.ListEveryRuntimeFunctionCodegenCalls` checks).
- **DLLs are never unloaded.** An object whose class lives in a DLL stays valid as long as the program runs.
- **How identity crosses images:**
  - each image brackets its own class registry section and registers it from its entry (`bobStart` for a program, `bobImageDllMain` for a bob DLL) with `bobRegisterClasses`, after setting the superclasses that are in other DLLs (`bobLinkClasses`);
  - selectors, and protocol descriptors (now with a qualified name), are per-image copies, matched by address and then by name in the runtime's slow paths (`bobMsgSendLookup`, `bobWitness`, `bobClassNew`);
  - a bob DLL exports its `bob.<unit>.…` and `class.<unit>.…` symbols, and importers reach another DLL's class objects through the import table (functions through the import library's thunks);
  - immortal string and array constants carry no class pointer, since nothing reads it and static data can't point into another image.
- **On macOS** (MX-11) the rest is the same, with other names:
  - `bobc --dll=bob api.bob` writes `libapi.dylib`, `api.bobi` and `api.h`, and `--dll` the first and the last. There's no import library: what uses a library is linked against the `.dylib` itself. The header's `API_API` is empty.
  - The shared runtime is `libbobrt.dylib`, and `libbobrtImage.a` is what each image has of its own. `bobc` copies the first, and the imported libraries, next to the image. Libraries are named `@rpath/…`, and programs look beside themselves (`@loader_path`). A C program says where with its own `-rpath`.
  - `Library load:` with a bare name looks where it does on Windows: beside the program, then in the system's folders ("Where a DLL is looked for" above). A plugin in a folder with a `libbobrt.dylib` of its own still uses the program's.
  - A program starts at a `main` of its own, and a library with a constructor. Both call `bobStartImage` (`platform/macos/macosImages.cpp`). The address of the symbol `bobLibraryImage`, which each bob library exports, stands for the library in the class registry.
  - A library exports only its own unit and its C functions. The modules linked into it are hidden, or macOS would take one copy for all.
  - With a library whose classes are laid out otherwise, macOS doesn't start the program ("Symbol not found"), and `Library load:` fails with `notFound`.
  - **Libraries stay loaded,** also those with C exports: `dlclose` succeeds and does nothing. macOS calls the runtime when a thread ends, and that code would be gone. So a library loaded again still has its threads' values, where Windows starts afresh.
- **On Linux** none of this is built yet (roadmap LX-21): `--dll=bob`, a program that imports a bob DLL, and one that uses `Library` are errors from `bobc` for `--target=linux`.
- Compile-time code doesn't load a bob DLL's code (it runs against `bobrt.dll`, not the compiler's runtime), so it can't call into one.
- A static module that both sides import (`pluginApi` with the `Plugin` protocol) is linked into each image; its protocols match by name. A class defined in such a module also has a copy in each image; the copies match by `BobClass::identity` (`"unit.Class#fingerprint"`, the module's interface fingerprint), so class `=`/`<>` (a pointer compare, then `bobClassSame`), `isKindOf:`, `c new`'s fit check and `Class named:` treat them as one class. A program's own classes have no identity and compare by address.

**New versions of a bob DLL** (P28-03)
A program, or another DLL, runs with a later version of a bob DLL than the one it was built with, without being built again. It uses the overrides the later version adds, or doesn't load.
- **Sends to a DLL's class go through the DLL.** It exports a function for each message of each exported class (`bob.ui.View.send.draw`, `bob.ui.View.class.send.kind`), which looks the implementation up in the receiver's class. That holds for messages with one implementation too, open or not, private ones a subclass sends to `self`, and class-side messages sent to a class by name. `--explain-dispatch` says "through ui.dll". The DLL's own sends, and everything between static modules, are compiled as before.
- **What a subclass elsewhere inherits is looked up when the image starts.** `bobLinkClasses` copies the superclass's vtable and class table slots into those the subclass doesn't fill itself, superclasses first. `super` sends and witness tables read those slots.
- **Layout symbols.** The DLL exports two symbols for each exported class, named after what importers have compiled in (`sema::fieldLayout`, `sema::messageLayout`): `bob.ui.View.layout.fields.<fingerprint>` (the fields' names, types, order and offsets) and `bob.ui.View.layout.messages.<fingerprint>` (the message slots and their types). A protocol has the second one, for its witness tables. An image imports the ones it relies on:
  - a subclass, both of every superclass in another DLL;
  - a class that implements the DLL's protocol, or a send through that protocol, the protocol's;
  - code that reads or sets a field directly, constructs with fields, or puts an object on the stack, the fields one.

  With a DLL laid out otherwise, Windows doesn't start the program ("entry point not found", exit code `0xC0000139`), and `Library load:` fails with `IoError notFound`. Code that only sends messages imports none, so a closed class can gain fields and messages.
- **`sema.breakingChange`.** `bobc --dll=bob` compares the new interface with the `.bobi` it's about to replace (`sema::breakingChanges`), and warns about each change that programs built with the old one can't cope with. `--compare-interface=released\ui.bobi` compares with that file instead, and each is an error: use it for a release, since the build before it may have replaced the interface already. It says nothing when the new version isn't one `import ui, <old version>;` accepts (another major version), or, without the option, for a `0.x` version or none.
  - **Breaking:** something exported is gone or has other types; a record, enum or named type is declared otherwise; an exported class's fields; an open class's or a protocol's messages; another superclass, a protocol dropped, or one added to an open class; `@[open]` added or removed; a first private subclass, or a new exported one, of a class with no open class below it (a `case` over its subclasses may not expect it); another failure type; `@[noalloc]` dropped; a parameter that may be kept now (programs may have put it on the stack); another contract on a message programs can override; `destroy` added or removed; less reflection.
  - **Not breaking:** overrides, new classes, new messages of closed classes, new unit messages, another value for a constant (programs keep the one they were built with).
- **Not checked when loading:** what isn't a class's or protocol's layout, such as a record passed by value or a changed parameter type. `sema.breakingChange` is the only guard there.
- **At build time nothing changes:** a program or module compiled against another interface of the DLL is still `sema.staleModule`.

**Strings into C (design §6.9 step 2)**
- An import's parameter may be `string` or `string?`. The call converts the argument to a NUL-terminated copy that lives until C returns. A nil `string?` is a null pointer.
  - **Encoding:** UTF-8 by default; `@[extern: "C", strings: utf16]` makes it UTF-16 (the Win32 `W` functions). Other values are `sema.invalidAttribute`, and so is `@[strings:]` without `@[extern:]`.
  - **Where the copy lives:** a 512-byte buffer in the caller's frame when the string fits (255 UTF-16 units or 511 bytes, plus the NUL), the heap for a longer one. It's freed after the call either way.
  - A string holding a NUL (`"admin\0.txt"`) traps (`a string passed to C contains a NUL`), since C would see only part of it.
  - An export can't take a string (`sema.notCType`): it takes `[pointer to: uint8]?` or `uint16` and reads it with the messages below. No C function returns a `string`: C's result is a pointer, and who frees it is the C API's business.
- **Back from C** (all need an unsafe region, all answer a new `string`, with invalid UTF-8 and unpaired surrogates as U+FFFD):
  - `string fromCString: p` (`p: pointer to: uint8`, up to the NUL) and `string fromCString: p count: n`;
  - `string fromUtf16: p` (`p: pointer to: uint16`) and `string fromUtf16: p count: n`.
  - The pointer isn't kept, so a pointer to a local buffer may be passed.
- `s utf16Count` is the string's length in UTF-16 units (`int64`), as C APIs that take a count want (`TextOutW`).
- `s utf16Into: buffer` (P21-05) writes the string's UTF-16 and a NUL into memory you own, for text that C reads after the call: a record's `[pointer to: uint16]?` field, which can't own a string.
  - `buffer` is a fixed array of `uint16` (a variable, written in place) or a `slice of: uint16`; anything else is `sema.typeMismatch`. It answers the units written, less the NUL (`int64`, the same as `utf16Count`). What's after the NUL is left as it was.
  - It traps before writing anything when the text and its NUL don't fit (`a string doesn't fit the buffer it's written into`), and on a NUL in the string, as imports do.
  - It needs no unsafe region and doesn't allocate. Taking the buffer's address for C does need one: `windowClass.lpszClassName := (buffer address) asPointer;`.

**Calling**
- A call to an import needs an unsafe region (`sema.unsafeRequired`). Compile-time code can't call one (`sema.invalidExtern`). Exports are called like any message.
- The escape analysis treats C parameters as not keeping what they're given, so `x address` can be passed.

**`cFunction { T… -> R }`**
- A plain code pointer, one word, never null: a local needs a value, a class field without one is required, and a record field or fixed-array element must be `cFunction { … }?` (nil is 0). It compares with `=`/`<>` by address. A named one (`type Op := cFunction { … };`) is always an alias.
- Its parameters and result must be C types (`sema.notCType`).
- A block literal where a `cFunction` (or optional one) is expected is checked as a block of that shape and must capture nothing (`sema.cFunctionCaptures`): no locals, parameters or `self` from around it. Its value is the address of a C-ABI thunk around the block's function.
- `f run`, `f run: a` or `f run: [a, b]` calls it (as for blocks, D18; `value…` is `sema.blockValue`), inside an unsafe region (`sema.unsafeRequired`); the arity must match (`sema.blockArity`).
- An optional one (`cFunction { … }?`, a COM function table's slot) is called the same way, without unwrapping it first: a nil one traps (`invalid pointer`) instead of jumping to 0 (P12-19).
- `Op fromValue: n`, on a named one, makes one from the address `n` (an `uint64`) and answers `Op?`, nil for 0. It needs an unsafe region (`sema.unsafeRequired`): nothing checks that there's a function of that shape there. It's how a boot loader calls the kernel it loaded.
- A `string` or `string?` argument for a text-pointer parameter (`[pointer to: uint16]?` as UTF-16, `[pointer to: uint8]?` as UTF-8, optional or not) converts for the call, as an import's string parameter does: a NUL-terminated copy freed after the call, nil for a nil `string?`. A `string?` for a non-optional pointer is `sema.typeMismatch`. A `volatile` pointer never takes one.

**Opaque handles (design §6.9 step 1)**
- `type HWND := opaque;` declares a handle: one word that C hands out and bob only passes back. Each declaration is its own type, so an `HDC` where an `HWND` belongs is `sema.typeMismatch`; `@[alias] type HMODULE := HINSTANCE;` names the same one. `@[alias]` on `opaque` itself is `sema.invalidAttribute`.
- Never null, like a pointer: a local needs a value, a class field without one is required, and a record field or fixed-array element must be `HWND?` (`sema.invalidElementType`, `sema.uninitializedReference`, naming it a "handle"). `HWND?` is one word, nil is 0, so it's a C type and what C's nullable handles are.
- There are no literals, arithmetic, ordering or conversions: `=`/`<>` compare two of the same type (or an optional one with nil) by value.
- `HWND fromValue: n` (an `uint64`) answers `HWND?`, nil for 0, and needs an unsafe region (`sema.unsafeRequired`): it can forge a handle (`HWND_BROADCAST`, `INVALID_HANDLE_VALUE`). `h value` is its bits as a `uint64`.
- Not reference counted, plain data (records may hold them), shareable between tasks, and in interfaces as `type HWND := opaque;`. Reflection's `typeName` is the handle's name.
- **Bases (P12-19):** `type HBRUSH := opaque inherits HGDIOBJ;` makes a handle that also stands for another, as C's AlsoUsableFor handles and COM interfaces do (`ID2D1SolidColorBrush` inherits `ID2D1Brush`). It converts implicitly to every ancestor, and an `HBRUSH?` to an `HGDIOBJ?`; never the other way. A base that isn't a handle is `sema.invalidBase`, and so is `inherits` after any type but `opaque` (`type Count := [pointer to: int32]? inherits HGDIOBJ;`; after a bare type name it's the parse error `parse.expectedType`). Interfaces write the `inherits` too.
- **Messages:** `extends HGDIOBJ { … }` gives a handle messages, and they reach every handle that inherits it. A handle's built-ins are the class-side `fromValue:` and the instance `value`.

**ABI (Windows x64, and the differences on the other systems)**
- For `--target=macos`, Apple's arm64 rules: a record of one to four equal reals or vectors goes in as many registers, any other of up to 16 bytes in integer registers, a larger one by reference; integers under 32 bits are widened. `sema.unsupported`: a record with bit-fields (below), an empty record, and a record with vectors as a variadic argument.
- For `--target=linux`, System V's rules for x86-64 (LX-12):
  - A record of up to 16 bytes is split into halves of 8 bytes. A half that holds only reals goes in a real register, any other in an integer one. A union's half is an integer one if any member has an integer there. A record of one `real32x4` or `real64x2` goes in one real register.
  - There are six integer registers and eight real ones. When too few are left for the whole record, all of it goes on the stack, and later arguments may still get those registers.
  - A record over 16 bytes, or with an unaligned field, is a copy on the stack. As a result it comes back through a hidden pointer, which takes the first integer register.
  - With AVX (`--cpu=v3`, `v4`, or `native` where it has it), a record of one 32-byte vector goes in one register. C code it's linked with has to be compiled for AVX too (`-march=x86-64-v3`), as between two C files.
  - Integers under 32 bits are widened by the caller, or for a result by the callee.
  - **`sema.unsupported`:** a record with bit-fields (below), and an empty record. So are three kinds of record by value that GCC and clang pass differently: one of up to 16 bytes with parts that are unaligned only past an array's first element, or only by an `@[align:]` (a packed record of 3 bytes in an array); with AVX, a union of a vector and an array over 16 bytes; and, with AVX, a record of one 32-byte vector as any argument of a variadic function (LX-14). Pass a pointer to it.
- **Records with bit-fields** can't be in a C signature for Linux or macOS (`sema.unsupported`, LX-13): bob lays bit-fields out by MSVC's rules on every system, and C there can lay out the same fields in another way.
  - That holds by value and through a pointer, for imports, exports and `cFunction`s, and for a type that leads to such a record: a record, union, array or enum that holds one, or a pointer in one. The error names the record that has the bit-fields.
  - In its place, declare an integer of the unit's size and take its bits with `shr` and `and`. In bob code such records work as on Windows, and a signature for Windows alone can go in a platform folder.
- Scalars, pointers and `cFunction`s pass as themselves; `bool` is zero-extended.
- On Windows, a record of 1, 2, 4 or 8 bytes passes and returns as an integer of that size. Any other record is passed as a pointer to a caller-made copy and returned through a hidden first (sret) pointer.
- An import is an internal always-inline wrapper with the message's bob symbol that converts and calls the C symbol, so every unit that sees the import (also through a module interface) has its own. An export is a C-named thunk that converts and calls the bob function. An import and an export of the same symbol in one unit are the same function.
- A `string` parameter crosses as a pointer to the converted copy (above).
- Interfaces: imports are written `@[static, extern: "C", symbol: "…"]` (plus `strings: utf16`) without a body. Exports are written as ordinary class-side messages.

## I/O ports and processor instructions (phase 9d, design §6.7)
**`port of: T`**
- An x86 I/O port number, stored as a `uint16` (port 0 is valid, so a port has a zero default and records hold it directly). `T` is the width it moves: `uint8`, `uint16` or `uint32`, never anything else (`sema.invalidPortType`).
- It's plain data: a C type, a pointee, a record field, and spelled `port of: T` in interfaces.

| Send | Result | Notes |
|---|---|---|
| `n asPort` | the context's port type | Unsafe. An integer literal is a `uint16` (out of range is a compile error). Another integer traps (`value out of range`) outside `0 to: 65535`. Without a port type from context: `sema.portNeedsType` |
| `n asPort: T`, `p asPort: T` | `port of: T` | Unsafe. From a port: the same number, another width |
| `p asPort` | the context's port type | Unsafe; the same number, the context's width |
| `p contents` | `T` | Unsafe. Exactly one `in` of `T`'s width |
| `p contents := v` | — | Unsafe. Exactly one `out` of `T`'s width |
| `p advancedBy: n` | the same port type | Unsafe. `n` is an `int64` in port numbers (a device's register bank); traps outside `0 to: 65535` |
| `p asUInt16` | `uint16` | The number; works in safe code |

**`Cpu`**
- A built-in name whose class-side messages are single processor instructions. Privileged ones need an unsafe region (`sema.unsafeRequired`, "runs a privileged processor instruction"); `pause`, `timestamp`, `codeSegment`, `cpuid:` and `cpuid:subleaf:` work in user mode, so they don't. Anything else is `sema.unknownMessage`, listing them.

| Message | Instruction | Arguments → result |
|---|---|---|
| `disableInterrupts`, `enableInterrupts`, `halt`, `pause` | `cli`, `sti`, `hlt`, `pause` | — |
| `timestamp` | `rdtsc` | → `uint64` |
| `codeSegment` | `mov %cs` (works in user mode) | → `uint64`, the selector an IDT gate needs |
| `cr0`, `cr2`, `cr3`, `cr4` / `cr0:`, `cr3:`, `cr4:` | `mov` from / to the control register | → `uint64` / `uint64` |
| `readMsr: n` / `writeMsr: n value: v` | `rdmsr` / `wrmsr` | `uint32` → `uint64` / `uint32`, `uint64` |
| `invalidatePage: address` | `invlpg` | `uint64` |
| `loadGdt: base limit: n`, `loadIdt: base limit: n` | `lgdt`, `lidt` | `uint64`, `uint16`; the compiler builds the 10-byte pseudo-descriptor on the stack |
| `cpuid: leaf`, `cpuid: leaf subleaf: s` | `cpuid` (subleaf 0 by default) | `uint32` (, `uint32`) → `CpuidResult` |

- `CpuidResult` is a built-in record `{ eax; ebx; ecx; edx }` of `uint32`. It can't be named; it comes from type inference (`id := Cpu cpuid: 1;`).

**Code generation**
- Each send is one LLVM inline asm call, `sideeffect`, with its registers named in the constraints (`{dx}`, `{al}`/`{ax}`/`{eax}`, `{ecx}` …) and a `~{memory}` clobber. So the optimiser never drops one whose result is unused, never merges or repeats one, and never moves a memory access across one (DMA buffers, MMIO set up before an `out`). They're x86-64 only: for macOS, which is arm64, a port's `contents` and every `Cpu` message but `pause` are `sema.notOnTarget`.
- Compile-time code can use the user-mode ones; they run on the compiler's own processor.

**More code from assembly**
- `bobc` takes `.obj` and `.lib` inputs after the `.bob` (or `.ll`) one. A program links them; a module adds `.obj` files to its static library, so its importers link nothing extra (a `.lib` given for a module is an error: link it into the program). `-c` takes none. For `--target=linux` and `--target=macos` the inputs are `.o` and `.a` files. Their C functions are imported with `@[extern: "C"]` (§ C functions).

## `Target` (TG-01)
What the program is **built for**: `--target=`, `--profile=` and `--cpu=`. (`Cpu` is the processor it's running on.) Checked in `analyzerTarget.cpp`.
- **Every answer is a constant** (`SendKind::constant`), so it costs nothing at run time. Compile-time code runs inside `bobc`, but gets the program's answers, not those of the machine doing the build.
- **An ordinary name.** `Target`, `TargetOs`, `TargetArchitecture` and `TargetProfile` are made on first use, and a unit's own declaration wins, as with `File`. `Target` has no values: only messages can use it (`sema.notAValue`).
- **In types too:** `array of: uint8 by: [0 to: Target pointerSize - 1]` ("Constants in a type").
- **An `if` or `case` on it has code for one side only:** see "Conditions decided when compiling" below.

| Message | Answers |
|---|---|
| `os` | `TargetOs windows`, `linux`, `macos`, or `none` for freestanding and UEFI programs |
| `isUnix`, `isApple` | `bool`: Linux and macOS; macOS |
| `architecture` | `TargetArchitecture x64` or `arm64` |
| `profile` | `TargetProfile hosted`, `freestanding` or `uefi` |
| `pointerSize` | `int64`: 8 |
| `isLittleEndian` | `true` |
| `cacheLineSize` | `int64`: 64, or 128 on macOS. How far apart to keep data that threads write, not a promise about the machine |
| `vectorSize` | `int64`: the widest vector register, in bytes. 16; 32 with AVX; 64 with AVX-512 |
| `cLongSize`, `wideCharSize` | `int64`: the size of C's `long` and `wchar_t`. 4 and 2 on Windows, freestanding and UEFI; 8 and 4 on Linux and macOS |
| `isCCharSigned` | `true`: whether C's `char` is signed |
| `has…` | `bool`: whether this build may use a processor feature without asking |

- **A `case` on `Target os` covers every member or has an `else`,** as for any enum. The enums hold only what this `bobc` can build for, so each port adds names, and a `case` that misses one is then an error (design.md §13, TD2). An unknown member is `sema.unknownMember`, which lists the ones there are.
- **Features** (`shared/targetFeatures.h`) are LLVM's answer for `--cpu=` (`driver::targetProcessor`). One that the processor's family doesn't have answers `false`. A `false` doesn't mean the user's machine lacks it: `Cpu cpuid:` asks that.

| `--cpu=` | True, besides those of the level before |
|---|---|
| `baseline` on x64 | none (SSE2 is always there) |
| `v2` | `hasSse3`, `hasSsse3`, `hasSse41`, `hasSse42`, `hasPopcnt`, `hasCmpxchg16b`, `hasCrc32c` |
| `v3` | `hasAvx`, `hasAvx2`, `hasFma`, `hasF16c`, `hasBmi`, `hasBmi2`, `hasLzcnt`, `hasMovbe` |
| `v4` | `hasAvx512` (F, BW, CD, DQ and VL together) |
| `native` on x64 | what this machine has, which may include `hasAes`, `hasPclmul`, `hasSha`, `hasVaes`, `hasGfni` and `hasAvx512Vnni` |
| `baseline` on macOS | `hasNeon`, `hasLse`, `hasCrc32`, `hasCrc32c`, `hasAes`, `hasSha`, `hasDotProduct`, `hasFp16`. `hasSve` and `hasSve2` are false |

- **Modules:** a module's answers are those of its own build. `--make` builds every module for the same target and `--cpu=`, and builds one again when they change. With `native` it can't tell two machines apart yet (TG-03).
- **In tools** there's no `--target=` or `--cpu=`: `Target` answers for the system of the document's platform folder, else the one the tool runs on, with the baseline processor and the document's profile.

## Conditions decided when compiling (TG-02)
The compiler works out some conditions itself. The side that then never runs, the **unused side**, is checked but has no code, at any `-O`. So it may use what this target doesn't have. Checked in `analyzerDecided.cpp`.
```text
if Target os = TargetOs windows { unsafe (self GetTickCount); }     # no code on Linux, and no reference to the C function
if Target profile = TargetProfile hosted { File write: text to: "log.txt" ifFailed { }; }    # fine in a freestanding program
```
- **Where:** `if` and `case`, as statements and as expressions, and the right side of an `and` or `or` whose left side settles it: `isWindows := Target os = TargetOs windows and (self check);`. Not `while`.
- **What's decided:** a condition made only of
  - messages to `Target`;
  - whole number and `bool` literals, and enum members;
  - constants made of the same, of this module or an imported one;
  - `=`, `<>`, `<`, `>`, `<=`, `>=`, `+`, `-`, `*`, `/`, `%`, `negated`, `and`, `or` and `isFalse`. Enum members compare by value, as they do at run time.
- **`f and false` is decided too,** and `f or true`, whatever `f` is. `f` still runs, as its effects count.
- **Anything else is an ordinary condition,** and both sides are compiled:
  - variables and sends of the program's own messages;
  - a constant that needs code to run. An imported constant has the value its interface gives, so there it's known;
  - reals, characters, strings, bit operations and conversions;
  - arithmetic whose result doesn't fit its type, or that divides by 0, since it traps or wraps when it runs;
  - the value blanks of a generic class, as its code is checked once for each way they're filled in, and shouldn't be accepted for only some.
- **A `case`** is decided when its subject is. It takes its one entry, or the `else`, and the others are unused sides.
- **Still checked in an unused side:** names, types, `unsafe`, failures, a `return` on every path, `@[noalloc]` on both sides (design.md §13, TD4), and warnings. A mistake there shows on every target.
- **Not reported there:** what this target doesn't have, `sema.platformHosted` and `sema.notOnTarget`, and `Interrupts runDeferred` in a hosted program (`sema.invalidDeferred`). They all go through `Analyzer::reportNotOnTarget`, so a new one follows the rule by itself. A type such as `File` is reported where kept code first names it.
- **Only what's written in the side is unused.** A message it sends, or a generic class it fills in, is compiled and checked as kept code. Code after `if Target isUnix { return 1; }` isn't a side either: put it in an `else`.
- **Declarations aren't in a side,** so they're refused as before: `extends Platform` in a hosted program, `@[interrupt]` on arm64, and a C signature the target can't have.
- **Compile-time code in an unused side** is checked and doesn't run, so a `compiler error:` there says nothing.
- **C functions that nothing calls** aren't referred to by the object file, decided conditions or not.
- `sema.alwaysTraps` doesn't look at unused sides.
- **`--explain-dispatch`** marks each: `not compiled: 'Target os = TargetOs windows' is false`. Nothing else in it is listed. For tools, the model has `unusedSides` (each with its reason), `decidedConditions` and `decidedCases`.

Tests: `Semantic.ConditionsDecidedWhenCompiling`, `Semantic.UnusedSidesAreCheckedButForTheTarget`, `LinuxTarget.UnusedSidesHaveNoCode`, `LinuxTarget.DecidedByAnotherModulesConstants`, `Freestanding.UnusedSidesMayUseTheSystem` and `run/decidedConditions.bob`.

## Interrupt handlers (phase 9e, design §6.8)
```bob
class Kernel {
    @[interrupt] msg timer: (frame: pointer to: InterruptFrame) { … }
    @[interrupt: 14] msg pageFault: (frame: pointer to: InterruptFrame) errorCode: (uint64) { … }
}
entry := Kernel interruptEntry: "pageFault";   # uint64, for the IDT
```
**Declaration** (`sema.invalidInterrupt` unless noted)
- `@[interrupt]` or `@[interrupt: n]` with n from 0 to 255 (else `sema.invalidAttribute`) on a message of a class. Like any message, it belongs to the object unless it's `@[static]` (design §6.8 decision 8; class-side handlers before that were written `@[interrupt, static]`). Not on the program, not in a protocol, not with `@[extern:]` or `@[compiletime]`. It returns nothing. Handlers are x86-64 only: for macOS, which is arm64, `@[interrupt]` is `sema.notOnTarget`.
- `InterruptFrame` is a built-in record `{ rip; cs; rflags; rsp; ss }` of `uint64`, the frame the CPU pushes. Unlike `CpuidResult` it can be named, and a declaration of the same name shadows it. Interfaces spell it unqualified.
- Parameters: `(frame: pointer to: InterruptFrame)`, then `errorCode: (uint64)` exactly when the CPU pushes one: n is one of 8, 10–14, 17, 21, 29 or 30. Other n from 0 to 31, n from 32 up and plain `@[interrupt]` take only the frame. The error message shows the expected declaration and says why.
- Sending the message from bob is `sema.interruptCall`; the error points to `interruptEntry:`.
- `C interruptEntry: "name"` (safe code) is a `uint64`: the address of the stub for the `@[static]` handler whose first keyword is `name`. The argument must be a string literal (`sema.invalidInterrupt`), naming an interrupt handler of `C` (`sema.unknownInterrupt`, which lists them). It works on imported classes too.
- **Handlers that belong to an object** (§6.8 decision 8):
  - **Binding:** `device interruptEntry: "irq"` binds `device` to that handler and answers its stub's address. The stub passes the object as `self`, ahead of the frame and error code.
    - The object is pinned: it's never released or counted as a leak, and retains and releases of it do nothing, so they're safe in the handler. It goes on the heap.
    - Binding the same object again is fine. A different one traps (`interruptBound`): each handler message serves one object.
  - `Class interruptEntry:` on an object's handler, or `object interruptEntry:` on a `@[static]` one, is `sema.unboundInterrupt`.
  - **What the handler may touch:** `self` (and messages sent to it, which are checked the same way) and its `@[atomic]` and `@[spinLock]` fields. A plain field is `sema.interruptUnsafe`, because the interrupted code may be in the middle of changing it. A `@[mutex]` field, a Semaphore or a `@[shareable]` object is `sema.interruptCannotWait`.
- **`@[spinLock]` fields** (freestanding profiles only, `sema.invalidSpinLock` otherwise) hold plain data: no reference-counted type (`sema.invalidSpinLock`).
  - Like `@[mutex]`, the field is reached only in `f use: { [v] … }` (`sema.mutexOutsideUse`), which moves the value into `v` and back on every exit.
  - `use:` saves the flags, turns interrupts off and takes the 8-byte lock word in front of the value. Leaving restores interrupts if they were on.
  - On one processor with interrupts off, a word that's already taken can never be freed, so taking it again traps (`lockReentry`).
  - `waitUntil:then:` is `sema.invalidSpinLock`: nothing can change the value while interrupts are off.
  - The field counts as protected for the inferred shareable rule. The generated `copy` copies the value under the lock.
- **`@[deferred] msg name { … }`** (freestanding profiles only, `sema.invalidDeferred`): an instance message with no parameters and no result, not interrupt/async/extern/compile-time/private (in a `private { }` group too).
  - **Sending it** (from a handler or anywhere) queues the receiver's work item, a 32-byte hidden field `deferred <selector>` after the class's own fields, so queuing never allocates. A second send before it runs does nothing. The item retains the object until it has run.
  - **`Interrupts runDeferred`** (freestanding only) runs everything queued, first in, first out, with interrupts on, and answers how many ran (`int64`). Work queued while it runs runs too. In a handler it's `sema.interruptUnsafe`.
  - The interrupt check doesn't follow a deferred send into its body, which runs later in normal code and may use plain fields.
- Runtime (`core/locks.cpp`): `bobInterruptBind`/`bobPin`, `bobSpinLock`/`bobSpinUnlock`, `bobDeferredQueue`/`bobDeferredRun`. The queue is changed only with interrupts off.
- Interfaces write `@[spinLock]` and `@[deferred]`, not the hidden work items, which the importer rebuilds in the same order.
- Units that import C functions from linked objects can have `@[constant]`s: see the compile-time section on C imports.

**Inferred checks.** They run once the unit has no other errors.
- **A handler is `@[noalloc]`** (§ `@[noalloc]`, phase 16); `@[allocates]` on one is `sema.invalidAttribute`. When it, or what it calls, may allocate, the error is `sema.interruptUnsafe`, worded for the handler: `interrupt handler 'tick:' must not allocate or touch reference counting (an interrupt can arrive in the middle of either): tick: → log: → format: makes a string`. Since phase 16 a handler may use string literals, stack objects and stack blocks, which never reach the allocator, and a C import only if it's declared `@[noalloc]`.
- **Sharing:** the handler and every bob message it calls (statically, or through a vtable to each implementation in the unit) may touch only the fields above, and must not wait or run deferred work. A plain field or `Interrupts runDeferred` is `sema.interruptUnsafe` (`interrupt handler 'irq:' runs while the interrupted code is stopped at any instruction: …`); a wait is `sema.interruptCannotWait`. A handler with a sharing error gets no `@[noalloc]` error as well.

**Code generation**
- The handler compiles as an ordinary Windows x64 function `(frame, errorCode)`, or `(self, frame, errorCode)` for an object's handler, whose stub loads `self` from the handler's `<symbol>.bound` slot. Next to it is a naked stub `<symbol>.interrupt`, with the handler's linkage. The stub pushes `rax rcx rdx r8–r11 rbp`, aligns `rsp` to 16 and saves `xmm0–xmm5`, runs `cld`, passes `rcx` = the frame (and `rdx` = the error code). It reserves 32 bytes of shadow space and calls the handler, then restores everything, drops the error code and runs `iretq`. Interrupts stay as the gate left them, off for an interrupt gate.
- The stub's address is used only by `interruptEntry:`, so the optimiser never changes the handler's calling convention.
- Not done: `swapgs` / entry from user mode, IST stacks, saving the full register state.

## Freestanding programs (phase 9f, design §6.4)
```bob
extends Platform {
    unsafe msg allocatePages: (count: uint64) -> [pointer to: uint8]? { … }
    msg freePages: (pages: pointer to: uint8) count: (uint64) { … }
    msg write: (bytes: slice of: uint8) stream: (int32) { … }
    msg halt: (reason: int32) { … }
}
```
**Profiles.** `--profile=hosted` (the default) is a console program for the system `--target=` names. `--profile=freestanding --entry=<symbol>` and `--profile=uefi` (entry `efi_main`, output `.efi`) build a program with no OS layer.
- A freestanding program has no `main` (`sema.invalidMain`). It starts at the `@[extern: "C"]` export whose C symbol is the entry (`sema.noEntry` if there's none). Without `-c`, `--profile=freestanding` needs `--entry=`, and `--entry=` is rejected for hosted builds.

**`extends Platform`** (only in a freestanding program unit; hosted: `sema.platformHosted`; a module: `sema.invalidPlatform`)
- The messages are class-side without `@[static]` and have no `self`. They can't be `@[extern:]` or `@[compiletime]` (`sema.invalidPlatform`), and bob code can't send them.
- Only the four hooks above and `msg nanoseconds -> int64` ("Console, File and Clock") exist (`sema.unknownPlatformHook` lists them), with exactly those parameter and result types (`sema.invalidPlatform` shows the declaration). Parameter names are free.
- Each is optional:
  - no `allocatePages:`: every allocation traps "out of memory" (also when it returns nil).
  - no `freePages:count:`: pages the runtime gives back are dropped.
  - no `write:stream:`: output is thrown away.
  - no `halt:`: nothing happens before the runtime runs `cli; hlt` forever, and it does the same after `halt:` returns.
- A user class or record named `Platform` shadows the built-in, and `extends Platform` then adds messages to it as usual.
- **Hooks are `@[noalloc]`** (§ `@[noalloc]`): the runtime calls them from inside its allocator and its traps. `@[allocates]` on one is `sema.invalidPlatform`. An allocation in a hook, or in what it calls, is `sema.platformUnsafe`, worded like the interrupt one: `Platform hook 'halt:' must not allocate or touch reference counting (…): halt: → log: makes a string`.

**Runtime and code generation**
- The program links `bobrtFreestanding.lib` (no `kernel32`), with `/subsystem:efi_application` (uefi) or `/subsystem:native` and `/entry:<symbol>`.
- The compiler always emits the C functions `bobPlatformAllocatePages(count)`, `bobPlatformFreePages(pages, count)`, `bobPlatformWrite(stream, bytes, count)`, `bobPlatformHalt(reason)` and `bobPlatformNanoseconds()`. Each one calls the hook, or does the default.
- The runtime's allocator asks for pages in regions of 1 MB and up, and cuts blocks up to 256 KB from them; it keeps the regions. Bigger blocks get their own run of pages, given back through `freePages:count:`. Pages needn't be zeroed: the runtime zeroes them. A growing large block is moved to a new run (allocate, copy, free). It assumes one processor and no reentrancy. Hosted programs use the same allocator over pages from the system (`VirtualAlloc`, `mmap`), with a heap for each thread (`docs/porting.md`).
- A trap writes `bob: runtime trap: <reason>` through `write:` (stream 2), then calls `halt:` with the reason number (`abi::TrapReason`, e.g. 8 for index out of range).

## Console, File and Clock (design §10.3)
```bob
Console printLine: "n = " + n printString;
line := Console readLine;                                     # string?, nil at the end of input
text := File readText: path ifFailed { [e] return 2; };      # string; e: IoError
log := File open: path mode: FileMode append ifFailed { [e] … };
log write: "entry\n" ifFailed { };
buffer: array of: uint8 by: [0 to: 4095];
n := log readInto: buffer ifFailed { [e] 0 };                # int64, 0 at the end
spent := Clock nanosecondsToRun: { self work };

msg load: (path: string) -> int64 {
    text := File readText: path;                              # a failure goes to the section
    return text codepoints count;
    error { [e] return if e = IoError notFound { 0 } else { -1 }; }
}
```
**Names.** `Console`, `Clock` and `File` are built-ins like `Cpu`. `File`, `IoError` and `FileMode` are created the first time a unit uses them, unless it declares those names itself (then its own wins).
- `IoError` is an enum: `notFound accessDenied alreadyExists invalidUtf8 closed other`.
- `FileMode` is an enum:
  - `read`: an existing file;
  - `write`: create or truncate;
  - `append`: create, every write goes to the end;
  - `readWrite`: an existing file.

**Failures are ordinary failures, never traps.** A `File` operation that can fail is a failing send with an `IoError` (an enum, so nothing allocates), handled like any other (see Error handling below):
- `ifFailed { [e] … }` after the send (`File readText: p ifFailed { … }`, `f size ifFailed { … }`). The parameter is optional and may be written `[e: IoError]`.
- Or the message's `error { [e] … }` section, which can pass the failure on with `fail e`.
- Unhandled, it's `sema.unhandledFailure`. On a send that can't fail (`isOpen`, `close`, `Console`, `Clock`), `ifFailed { }` is `sema.cannotFail`.
- There are no plain forms answering an optional or a `bool`: one send means one thing wherever it's written. (`Console readLine`'s nil is the end of input, not a failure.)

| Send | Result | Notes |
|---|---|---|
| `Console print: s`, `printLine: s`, `error: s` | — | stdout, stdout plus `"\n"`, stderr; never fail |
| `Console readLine` | `string?` | One line of stdin without `\n`/`\r\n`; nil at the end. Invalid UTF-8 becomes U+FFFD. A console's input is converted from UTF-16 |
| `Console writeTrace` | — | The current error-return trace to stderr; allocates nothing (see "Error-return traces") |
| `Console trace` | `array of: TraceStep` | The same steps as values, oldest first; empty when traces are off |
| `Clock nanoseconds` | `int64` | Monotonic, from an arbitrary start (QueryPerformanceCounter; on Linux `CLOCK_MONOTONIC` and on macOS `CLOCK_UPTIME_RAW`, which stop while the machine sleeps) |
| `Clock wallNanoseconds` | `int64` | Since 1970-01-01 UTC |
| `Clock nanosecondsToRun: { … }` | `int64` | The block is inlined |
| `File readText: path` | `string`, fails | The whole file; not valid UTF-8 → `invalidUtf8` |
| `File readBytes: path` | `array of: uint8`, fails | The whole file |
| `File write: bytes to: path` | —, fails | Creates or truncates |
| `File open: path mode: m` | `File`, fails | |
| `f readInto: target` | `int64`, fails | Bytes read, 0 at the end. `target` is a fixed array of `uint8` (a variable: its bytes are written in place) or a `slice of: uint8` |
| `f write: bytes` | —, fails | All of them |
| `f seek: offset` | —, fails | From the start |
| `f size` | `int64`, fails | |
| `f isOpen` | `bool` | |
| `f close` | — | |

- **Bytes to write:** a `string`, an `array of: uint8`, a fixed array of `uint8`, or a `slice of: uint8`. An array literal there is bytes (`File write: [104, 105] to: p`). Anything else is `sema.typeMismatch`.
- **Paths** are UTF-8 strings (converted to UTF-16 on Windows). An empty path is `notFound`.
- **Closing.** A `File` is an object (it can sit in fields and containers, and `File?` is nil-able). It has one private field, its handle. Its last release closes the handle, so files close deterministically, like RAII. `close` does it early.
  - After `close`, and on a default-constructed `File`, every operation fails with `closed`.
  - Windows opens files shared for reading, so a second open for writing while one is held fails with `accessDenied`.
- **On Linux and macOS** (`--target=linux`, `--target=macos`):
  - Nothing locks an open file: a second open for writing succeeds, and both write.
  - Failures give the same `IoError` as on Windows. `accessDenied` is also a folder, a read-only file system, a program that's running, or reading a file opened for writing (and the other way round). A full disk is `other`.
  - The folder separator is `/`, which Windows takes too. Names are case-sensitive on most Linux file systems; on macOS's usual one they aren't.
  - Files in `/proc`, pipes and devices say their size is 0, and so does `f size`. `File readText:` and `readBytes:` read such a file until it ends, so one that never ends (`/dev/zero`) runs out of memory. Files in `/sys` say 4096 and hold less, which is all they answer.
- **Other messages** on `Console`, `Clock` or a `File` are `sema.unknownMessage`, which lists the ones they understand.
- **Freestanding** (`--profile=freestanding|uefi`):
  - `Console` writes through the `write:` hook, and `readLine` is always nil.
  - `Clock nanoseconds` calls the optional `Platform` hook `msg nanoseconds -> int64`, or counts processor timestamp ticks without one. `wallNanoseconds` is 0.
  - `File` is `sema.platformHosted`, except in an unused side ("Conditions decided when compiling").
- **Compile-time code** can use all of them. Its console output is collected by the compiler.
- **Code generation:** one runtime call per send (`core/io.cpp`, C functions `bobConsole*`/`bobFile*`/`bobClock*`). The error code (the `IoError` + 1, 0 for success) comes back in a stack slot; on failure the code branches to the `ifFailed { }` block or the error section, as `emitFailingSend` does for a message's slot. The model records a `Failure` for the send like any other (`SemanticModel::failures`). The OS work is `platform.h`'s (`docs/porting.md`).

## Tasks and durations (design §10.4, stages 1–4)
```bob
t := { return self sumTo: n; } start;                  # Task of: int64, running on another thread
total := t wait;                                       # blocks until done
maybe := t wait: 500 milliseconds;                     # int64?, nil if still running
total := t wait: 2 seconds ifTimedOut: { return 0; };  # or the block's value
jobs: array of: [Task of: string];
```
**`{ … } start`** runs the block on the default pool and answers a `Task of: R`, where `R` is the block's result. A block with no result gives a bare `Task`. **`{ … } startOnNewThread`** is the same, on a thread of its own, for long or blocking work.
- The receiver must be a block literal without parameters (`sema.startNeedsBlock`), so the compiler can see what it uses.
- **It copies what it captures** when it starts: the environment of a started block holds values, never shared variables. Assigning or changing (`add:`, `at:put:`, `remove…`) a captured variable inside it is `sema.startedBlockAssigns`. Changes made by the starting code after `start` aren't seen.
- **Everything it captures, and its result, must be shareable** (`sema.notShareable`, which says why):
  - shareable: numbers, `bool`, `char`, enums, strings, containers, records and optionals of shareable things, `Task`s, `TaskPool`s, `Semaphore`s, `@[shareable]` objects, and objects whose every field is `@[atomic]` or `@[mutex]`;
  - not shareable: objects (including `self` in an instance message), blocks, pointers and slices, and containers, records and optionals holding them. The message says which part: "its elements can't be shared: …", "its field 'x' can't be shared: …".
- **Where the check applies** (the complete list, design §10.4 stage 5): what started blocks capture and answer; the receiver, parameters and result of `@[async]` messages; the parameters and result of a shareable class's public messages and its public fields' types; and `copy` of a shareable class (below). The only variables outside messages and objects are `@[threadLocal]`, whose types must be shareable too ("Thread-local variables" below), so nothing else can reach another task. `unsafe` code is outside the check.
- `{ … } run` still runs a block in place.

**`Tasks run: { [group] … }`** (stage 2) is structured: every task started with `group start: { … }` finishes before the block is left.
```bob
total := Tasks run: { [group]
    a := group start: { return self sumTo: n; };
    b := group start: { return self sumTo: m; };
    return a wait + b wait;
};
```
- **Inlined.** The argument must be a block literal with one parameter (`sema.inlinedNeedsBlock`). What it returns is the send's value.
- **`group start: { … }`** follows exactly the rules of `{ … } start`. It answers the `Task`, which may be waited on, kept and outlive the block. The group holds its own reference.
- **The group parameter** (type `Tasks`) understands only `start:`, `start:on:` and `start:onNewThread:`. It must be sent directly in its block; inlined blocks such as `for`, `do:` and `to:do:` count. From another block it is `sema.groupOutsideRun`.
  - It isn't a value: declaring a `Tasks` variable, parameter or field is `sema.notAValue`, and `h := group` can't be inferred.
  - A started block can't capture it (`sema.notShareable`). Nested work in a task uses its own `Tasks run:`.
- **Every exit waits.** The end of the block, its `return`, and a failing send in it that nothing handles there (the failure goes on to the message's `error` section or its caller) all wait for the group's tasks first, innermost group first, then release them.
- **Pools:** `Tasks run: { … } on: pool` starts the group's tasks on `pool`, and `group start: { … } on: pool` starts one task there, overriding the group's pool. Without either they use the default pool. The pool argument must be a `TaskPool` (`sema.typeMismatch`). It is evaluated before the block runs, and the group holds it until it has waited.
- Runtime: `bobTaskGroupCreate` (with the group's pool, or null), `bobTaskGroupAdd` (retains the task) and `bobTaskGroupWait` (waits for each task, releases it and the pool, frees the group). The group is used only by the code running the block, so it takes no lock.

**`TaskPool`** (design §10.4 decision 9): workers that tasks can be started on, to cap how many run at once or keep blocking work off the default pool.
```bob
io := TaskPool threads: 4;
t := io start: { return self fetch: url; };     # Task of: string
```
- **`TaskPool threads: n`** makes a pool with exactly `n` workers (`n` is an `int64`). Outside 1 to 65535 it traps (`valueOutOfRange`). Its other class-side messages and any message but `start:` on a pool are `sema.unknownMessage`.
- **`pool start: { … }`** follows the rules of `{ … } start` and answers its `Task`.
- **First in, first out:** `TaskPool threads: 1` runs its tasks one at a time, in the order they were started.
- **Not replaced while blocked:** unlike the default pool's, a worker that blocks in `wait` isn't replaced, so the cap holds. On a one-thread pool, an untimed `wait` for a task queued on the same pool can never finish and traps (`waitOnOwnPool`). On a larger pool, enough tasks waiting for tasks queued behind them can deadlock.
- **A value:** reference counted, held in variables, fields, containers and optionals (one word), and shareable, so started blocks can capture it.
- **Lifetime:** when the last reference goes, the pool runs every task already queued, then its workers leave.
- **`@[async]` sends always use the default pool.** To run one elsewhere, leave the message plain and write `io start: { return self fetch: url; }`.
- Runtime: `bobTaskPoolCreate` and `bobTaskStartIn`. Freestanding programs have no threads, so a pool has no workers and `start:` runs the block in place.

**`@[atomic]` and `@[mutex]` fields** (stage 6, design §10.4 decision 7) are class fields that many tasks can use at once.
```bob
class Stats {                                    # shareable: every field is @[atomic] or @[mutex]
    public { @[atomic] hits: int64; }
    private { @[mutex] totals: dictionary of: int64; }
    msg hit -> int64 { return hits add: 1; }
    msg note: (k: string) { totals use: { [t] t at: k put: (t at: k ifAbsent: { return 0; }) + 1; }; }
}
```
- **Shareable by inference.** A class whose every field, inherited ones included, is `@[atomic]` or `@[mutex]` (at least one) is shareable (`ClassInfo::isSynchronized`). Its messages take no turn and run on many tasks at once.
  - With a plain field left, crossing to a task is `sema.notShareable`, naming that field.
  - A subclass of such a class must keep every field protected (`sema.synchronizedSubclass`).
  - Its instance messages may be `@[async]` (started on the default pool).
  - Reflection lists none of its fields.
- **Where they're allowed:** class fields only.
  - On a record field or a local, they're `sema.invalidAttribute`. A started block gets a copy of a local, so there's nothing to share.
  - They're also `sema.invalidAttribute` in a `@[shareable]` class (its turn already protects plain fields), combined with each other, with `@[weak]`/`@[unowned]`, or with a value. So is a `@[mutex]` or `@[spinLock]` field in `readable { }`: reading it takes the lock, which also lets the block change it.
- **`@[atomic]`** holds an integer, `bool`, enum or pointer (`sema.invalidAtomic` otherwise).
  - Every read and `:=` is a sequentially consistent atomic load or store. `bool` is a byte in memory.
  - **One-step updates:**
    - `f add: n` and `f subtract: n` (integers) answer the new value and trap on overflow; `f incr`, `f decr`, `f incr: n` and `f decr: n` are the same;
    - `f exchange: v` answers the old value;
    - `f compare: expected swap: new` answers whether it swapped.
    
    They work on a bare field, on `o.f`, and through a public accessor (`stats hits add: 1`).
  - **A two-step update** (`hits := hits + 1`, `s hits: s hits + 1`, anything that reads the field it assigns) is `sema.atomicUpdate`, pointing to `add:`.
  - Other messages see the loaded value.
  - **Reading gives a value, not the cell.** The field is a cell only while it's the receiver of one of the updates above. Anywhere else, naming it loads it once:
    ```bob
    x := stats hits;        # x is an ordinary int64: the value at this moment
    x add: 1;               # sema.unknownMessage: x is a copy, not the field
    stats hits add: 1;      # the field itself, one atomic step
    return hits;            # a load
    ```
    So a local, a parameter or a result never aliases an atomic field. Only the generated accessor (`stats hits`) passes the cell through. A message you write that returns the field (`msg count -> int64 { return hits; }`) returns a loaded value, and `stats count add: 1` is `sema.unknownMessage`.
- **`@[mutex]`** holds values only (anything shareable: numbers, strings, containers, records, optionals, shareable objects; `sema.invalidMutex` otherwise). Whatever leaves the lock is a copy.
  - **Reached only through its lock:** naming the field anywhere but as the receiver of `use:` or `waitUntil:then:` is `sema.mutexOutsideUse`, including assigning it.
  - **`f use: { [v] … }`** is inlined. It holds the lock while the block runs. `v` is the value, changed in place: `v add: x`, `v at:put:`, `v := new`, and field assignment for a record. The block's value is the send's value.
  - **`f waitUntil: { [v] return condition; } then: { [v] … }`:**
    - takes the lock and tests the condition;
    - while it's false, gives the lock up until the next release, then tests again;
    - runs the second block once the condition holds.
    
    Every release of the lock wakes the waiters, so there are no lost wake-ups.
  - **Every exit unlocks:** the end, `return`, and a failing send in the block that nothing handles there, innermost first, interleaved with `Tasks run:` groups.
  - **Traps:**
    - taking a lock the thread already holds (a `use:` reached from inside its own `use:`) is `lockReentry`;
    - `waitUntil:` with a false condition and no task running is `waitAlone`.
  - **Layout:** a 48-byte `BobMutex` (guard, owner thread, FIFO of waiters, threads parked in `waitUntil:`) sits in front of the value.
  - **Codegen:** the value is moved into `v` with no retain, so changes happen in place without copying. It's moved back and `v` cleared on every exit.
  - **Generated `copy`:** reads `@[atomic]` fields atomically and copies each mutex value while holding its lock. The copy gets fresh locks.
- **`Semaphore count: n`** (`n` ≥ 0, else `valueOutOfRange`) is a shareable, reference-counted value: a count of uses.
  - `s use: { … }` is inlined. It acquires, runs the block, and releases on every exit. Its value is the block's value.
  - `s acquire` waits while the count is 0. With no task running to release it, that's `waitAlone`.
  - `s release` hands a unit straight to the first waiter.
  - Other messages are `sema.unknownMessage`.
- **Runtime** (`core/locks.cpp`): `bobMutexLock`/`bobMutexUnlock`/`bobMutexWait` and `bobSemaphoreCreate`/`Acquire`/`Release`.
  - Waiters queue first in, first out, each on its own `Signal` (see Tasks, "Waiting").
  - A default-pool worker that waits is replaced, as in `wait`.
- **Interfaces** write `@[atomic]`/`@[mutex]` on fields.
- **Compile-time code** can't use them (`sema.invalidAtomic` / `sema.invalidMutex`).

**`@[async] msg`** (stage 3): sending it starts the body on the default pool and answers `Task of: R` at once, where `R` is the declared result (a bare `Task` for none). Inside the body, `return` gives an `R` as usual.
```bob
@[async] msg total: (values: array of: int64) -> int64 { … }
t := async self total: numbers;     # Task of: int64
sum := t wait;
sum2 := (async self total: more) wait;
```
- **The send is marked `async`** (D8.1, design §10.4 decision 2), so a reader sees where a task starts.
  - A send of an `@[async]` message without the mark is `sema.asyncUnmarked`. The fix-it inserts `async ` in front, or `(async …)` around the send when it is the receiver of another send (`self later wait` → `(async self later) wait`).
  - `async` in front of anything else (a plain send, a literal) is `sema.asyncMark`, with a fix-it removing it; to run other work on another thread, use `{ … } start`.
  - The mark covers the send in front of a failure clause: `async x foo ifFailed { … }` is the clause on the async send, which can't fail (`sema.cannotFail`).
  - Nothing else is marked: the enclosing message needs nothing, and waiting (`wait`) is an ordinary send. Interfaces being imported aren't checked.
- **Allowed on:**
  - program messages;
  - `@[static]` class-side messages;
  - extension messages, both class-side and instance ones on a value type, where `self` is a copy.
- **`sema.invalidAsync` on:**
  - instance messages of a class that isn't `@[shareable]`, shareable by inference (every field `@[atomic]` or `@[mutex]`) or `@[runsOn:]` an executor: `self` would be shared;
  - `main` and Platform hooks;
  - `@[compiletime]`, `@[extern]` and `@[interrupt]` messages;
  - a send from compile-time code.
- **Sharing:** the receiver, every parameter and the result must be shareable (`sema.notShareable`, naming which one).
- **Arguments are copied** when the send starts the task, so later changes in the caller aren't seen.
- **Codegen:** an `@[async]` message keeps its ordinary body function. Sends call `<symbol>.start` instead, which:
  - copies the arguments (retained) into an environment object whose destroy releases them;
  - calls `bobTaskStart` with a `<symbol>.run` thunk that calls the body and stores its result in the task.
  
  The interface writes `@[async]`, and importers call the module's `.start`.

**`@[shareable]` classes** (stage 4, design §10.4 decision 6): an object other tasks may use, whose messages run one at a time.
```bob
@[shareable] class Counter {
    public { total: int64 := 0; }
    private { msg add: (n: int64) { total := total + n; } }
    msg bump { self add: 1; }                  # c bump: waits its turn, then runs here
    @[async] msg record: (n: int64) { … }         # async c record: 5: queued on c, answers a Task
}
```
- **Sharing:** a shareable class's objects are shareable values. They can be captured by started blocks and passed to `@[async]` sends.
- **Plain sends from outside** (any receiver but `self`/`super` in the class's own code) **take the object's turn.** The caller waits for whoever is inside to finish, then runs the message on its own thread.
  - The arguments are evaluated before the turn is taken.
  - Public field reads (`c total`) take the turn too, and answer a copy.
- **`@[async]` instance messages** are allowed only on shareable classes (and on `@[runsOn:]` classes, below). A send queues the message on the object and answers `Task of: R`; it runs on the default pool inside the turn.
  - **One order:** plain and async sends share a single first-come-first-served order.
  - **Queued:** sends to `self` are queued, never run directly. The vtable slot holds the `.start`.
  - **Overrides** must keep `@[async]` (`sema.overrideMismatch`), and an async message can't meet a protocol requirement (`sema.invalidAsync`).
- **Inside,** sends to `self` and `super`, and bare field names, are direct (no turn). A started block isn't inside: there, sends to `self` take the turn, bare fields of `self` are `sema.shareableField`, and changing one is `sema.readOnlyField`.
- **The whole chain:**
  - a shareable class's base must be shareable (`sema.shareableBase`);
  - subclasses are shareable automatically;
  - protocols can't be shareable (`sema.invalidAttribute`);
  - a shareable class must define each protocol message itself rather than adopt a default (`sema.shareableDefault`), because a default's sends to `self` go through the protocol.
- **What crosses must be shareable** (`sema.notShareable`): the parameters and result of every public message, and every public field's type. Private messages (§ Classes) are unrestricted.
- **From outside, fields:**
  - `c total: 5` is `sema.readOnlyField`;
  - `.` on another instance of the class is `sema.shareableField`.
- **Extensions** of an imported shareable class are outside code:
  - each send and public-field read in them takes its turn;
  - bare field names are `sema.shareableField`;
  - field writes are `sema.readOnlyField`.
  
  `@[shareable, extensionsInside]` makes them inside: the call takes the turn and the body uses the fields directly. Without `@[shareable]` it's `sema.invalidAttribute`.
- **Waiting on its own queue:** `self later wait`, or a local initialized from `self later` and then waited on, in the same message is `sema.waitOnOwnQueue`. Other cases trap at runtime (`waitOnOwnQueue`), naming both messages.
- **Re-entry:** a send that comes back into an object on the thread already inside it (A → B → A) traps (`shareableReentry`). The message names the message sent and the one running.
- **Interrupt handlers** can't send to shareable objects (`sema.interruptCannotWait`). The only object a handler reaches is the one bound to it (§ Interrupt handlers).
- **Reflection:** a shareable class lists no fields, `perform:` takes the turn, and `@[async]` messages aren't listed.
- **`copy`** (stage 5): the generated `copy` shares reference fields, so it's allowed only when every field, inherited ones included, is shareable.
  - `x copy` (also `self copy`) on a class with a field that isn't is `sema.shareableCopy`, naming the field.
  - When only a subclass adds such a field, a `copy` sent through the base class reaches the subclass's generated `copy`, which traps (`shareableCopy`), naming the class and the field.
  - A `copy` the class declares itself is an ordinary public message.
- **Layout:** a 40-byte `BobTurn` sits between the header and the first field: guard, owning thread, running message, and a FIFO of waiters. `copy` gives the new object a fresh one.
- **Runtime:**
  - `bobTurnEnter`/`bobTurnLeave` wrap each outside call.
  - `bobTaskStartOn` queues an async message.
  - Leaving hands the turn straight to the first waiter: a waiting thread is signalled, or a queued task goes to the pool.
  - Waiting threads on pool workers are replaced, as in `wait`.
  - `platformCurrentThread` identifies the owner.
- **Interfaces** write `@[…, shareable]` / `extensionsInside` on the class.

**`Task of: T`** is a reference-counted value: it can be held in variables, fields, containers and optionals (`[Task of: T]?` is one word).
- `t wait`: blocks until the task is done and answers its result (a copy, so every `wait` gets its own reference; waiting again is fine).
- `t wait: d`: an optional result, nil if still running after `d`. For a `Task` with no result it answers `bool`, whether it finished.
- `t wait: d ifTimedOut: { … }`: answers the result; on timeout the value the block returns stands in for it.
- A timeout doesn't stop the task.
- `t isDone`: polls without waiting.
- **Arguments:** the `Duration` argument can't be a bare literal (`sema.durationNeedsUnit`: write `5 milliseconds`). Other messages are `sema.unknownMessage`.

**Failing tasks** (design §5.6 item 4, §10.4). An `@[async]` message that fails answers a `Task of: R fails: E` (`Task fails: E` with no result), where `E` is what a send of the message would have to handle (overrides below a vtable send included).
```bob
@[async] msg load: (path: string) -> Config { … fail ConfigError missing; … }
t := async self load: "app.cfg";                   # Task of: Config fails: ConfigError
c := t wait ifFailed { [e] Config defaults };     # or the message's error section
```
- **The waits fail:** `wait`, `wait: d` and `wait: d ifTimedOut: { … }` fail with `E` when the task failed, and are handled like any failing send: `ifFailed { }` (`t wait: d ifFailed { … }` and `t wait: d ifTimedOut: { … } ifFailed { … }` work too) or the error section. Unhandled, it's `sema.unhandledFailure`. A task that timed out hasn't failed. `isDone` doesn't fail; a failed task is done.
- **Every wait gets the error,** its own copy (a reference for an object or a heap string).
- **Written types.** `Task of: R fails: E` and `Task fails: E` can be written wherever a type can (fields, parameters, containers). A failing task and a plain `Task of: R` don't convert either way, so the failure can't be lost by storing the task. `E` must be an error type (`sema.invalidFailure`).
- **Dropping one is an error:** a statement that starts a failing task and discards it (`async self load: p;`) is `sema.droppedFailure`, since nothing could ever see its failure. A task that's kept and never waited on releases its error with the task, silently.
- **The error crosses threads,** so it must be shareable (`sema.notShareable` on the message, like its parameters and result).
- **Families:** any `@[async]` message may fail, including instance messages of `@[shareable]` classes and extension messages. A non-failing `@[async]` message in a failing family takes the slot too; its tasks just never fail.
- **Traces** stay on their own thread. A failed wait starts a new trace at the wait (`'Task wait': fails`), then goes on as usual (`caught`, `passes it on`).
- **Codegen.** A failing family's task keeps `{ result, { i1 failed, E error } }` where a plain task keeps its result (`taskOutcomeType`); the `.run` thunk passes the inner slot to the body, and the task's zeroed memory means "not failed". Its element descriptor releases the error when the task failed and the result otherwise. A wait reads the flag only after the task is done, then goes through `emitOutcome`, shared with `File`'s runtime failures.

**Thread options** (P26-02, 2026-12-27) say how a task's own thread runs.
```bob
audio := { self renderLoop; } startOnNewThread: (ThreadOptions name: "audio" priority: ThreadPriority realtime);
Tasks run: { [group]
    group start: { self pumpMessages; } onNewThread: (ThreadOptions apartment: ComApartment sta);
};
```
- **`ThreadOptions`** is a built-in class. Give only the fields you need; `options: ThreadOptions;` has every default. Its enums are `ThreadPriority` and `ComApartment`. All three are made on first use, unless the unit declares the name itself (as for `File`).

| Field | Type | Meaning |
|---|---|---|
| `name` | `string` | What debuggers and profilers show. Empty: no name |
| `stackSize` | `int64` | Bytes of address space for the stack, rounded up by Windows. 0: the program's default |
| `priority` | `ThreadPriority?` | `idle`, `low`, `normal`, `high`, `realtime`: Windows' `IDLE`, `LOWEST`, `NORMAL`, `HIGHEST`, `TIME_CRITICAL`. nil: normal |
| `processors` | `array of: int64` | The logical processors it may run on, 0 to 63. Empty: all |
| `apartment` | `ComApartment?` | `sta` or `mta`: the COM apartment the thread joins. nil: none. **Only on Windows** (`sema.notOnTarget`) |

- **The options are read when the task starts**, and set before its block runs. Changing the object later doesn't affect the task.
- **The block** follows the rules of `{ … } start`.
- **Bad options trap** in the starting code (`valueOutOfRange`): a negative `stackSize`, or a processor that doesn't exist or that the program may not use.
- **When Windows can't create the thread**, `startOnNewThread` traps with or without options (`threadNotStarted`). It also does when COM can't be set up. Before P26-02 the block then silently ran on the caller's thread.
- **`apartment`** calls `CoInitializeEx` before the block, and `CoUninitialize` after the task has let go of everything: the block's variables, what it captured, and a result nobody kept.
  - A COM object that outlives its task, as in a result somebody waits for, outlives the apartment too. Hand over plain values, or an agile reference (docs/bobimport.md) while the thread still runs.
  - An STA thread must run its own message loop. A `wait` in it doesn't pump messages.
  - **Only Windows has COM** (LD4, TG-06). In a program for Linux or macOS, the field is `sema.notOnTarget` wherever it's used: given to a constructor, set, or read, `nil` included. An unused side may use it: `if Target os = TargetOs windows { options apartment := ComApartment sta; }`. `ComApartment` itself is on every system. The other fields work on every system, each in the way listed below.
- **Hosted only:** in a freestanding program these names and messages are `sema.platformHosted`, except in an unused side ("Conditions decided when compiling"). In compile-time code the messages are `sema.invalidThread`.
- **On Linux:**
  - **`name`** keeps 15 bytes: a longer one is cut, never inside a character.
  - **`stackSize`** is rounded up to 64 KB. 0 gives what `ulimit -s` says, usually 8 MB.
  - **`priority`:** `idle` is `SCHED_IDLE`, `low` adds 10 to the nice value, `high` takes 10 off, and `realtime` is `SCHED_FIFO`. One the system refuses traps (`threadNotStarted`): `high` and `realtime` usually need `CAP_SYS_NICE`, or a raised `ulimit -e` or `ulimit -r`.
  - **A thread that an `idle` or `low` one starts** runs at that priority too, whatever its own options say, as Linux lets only privileged threads go back up. This includes pool workers. One that a `high` or `realtime` thread starts is normal.
  - **`processors`** is checked against those the program may use, which `taskset` or a container can limit. The default pool has a worker for each of them.
- **On macOS:**
  - **`name`** keeps 63 bytes, and is cut as on Linux.
  - **`stackSize`** is rounded up to 64 KB. 0 gives 8 MB.
  - **`priority`:** `idle`, `low` and `high` are the quality-of-service classes background, utility and user-interactive; `realtime` is `SCHED_FIFO` at its highest priority. None needs special rights, and a thread that such a thread starts is normal (MD6).
  - **`processors`:** macOS can't keep a thread on some of them. Naming all of them works, naming some traps (`threadNotStarted`), and one that doesn't exist traps as elsewhere (MD5).
- **Runtime:** `bobTaskStartThreadWith`. The thread is created suspended and resumed once its options are set. `SetThreadDescription` and ole32 are found at run time, so programs don't depend on them.

**`Thread current`** (P26-01, 2026-12-27) answers a `ThreadId`, the thread the code runs on.
```bob
@[shareable] class Log { private { owner: ThreadId := Thread current; } }
check that: Thread current = uiThread;
```
- **`ThreadId`** is a built-in distinct `uint64`: it's shareable plain data, compares, prints, and can be a key. `value` is its number.
- **A number is never 0 and never given out twice** while the program runs, though Windows does reuse its own. The numbers follow no order: a thread gets one when it first asks. On macOS it's the system's own number for the thread, which it gives to no other.
- **Any thread has one**, also a thread that C code started. A program and its bob DLLs share the numbering.
- **It only identifies.** `Thread` takes no other message, and it isn't a value: declaring a variable, field, parameter or result of type `Thread` is `sema.notAValue`, as for `Console`, `Clock`, `Cpu` and `Interrupts`.
- **A task stays on one thread** from start to end. Tasks on the same pool worker see the same id, one after the other.
- It allocates nothing and leaves the C error (`GetLastError`) alone. In a freestanding program it's always 1.
- **Compile-time code** can't use it (`sema.invalidThread`).
- **Runtime:** `bobThreadCurrent`, from `platformThreadNumber`. `@[shareable]` turns keep using the OS's number.

**Native handles** (P26-03, 2026-12-27) are for C functions that want the thread itself.
```bob
audio := { self renderLoop; } startOnNewThread;
unsafe (self setPriorityBoost: audio nativeHandle disabled: 1);
kept := audio duplicateNativeHandle;      # a NativeThread, which closes its handle itself
```

| Send | Answers | Open until |
|---|---|---|
| `t nativeHandle` | `uint64`, the Windows `HANDLE` of the task's own thread | the task's last reference goes, also after the thread has ended |
| `Thread current nativeHandle` | `uint64`, the running thread's | that thread ends |
| `t duplicateNativeHandle`, `Thread current duplicateNativeHandle` | a `NativeThread` with a new handle to the same thread | the `NativeThread`'s last reference goes |
| `n nativeHandle` (a `NativeThread`) | `uint64`, its handle | as above |

- **`nativeHandle` needs an unsafe region** (`sema.unsafeRequired`), since nothing stops the number from being used after the handle is closed. `duplicateNativeHandle` doesn't.
- **For a handle type of your own**, write `HANDLE fromValue: t nativeHandle`.
- **Only a task from `startOnNewThread` has one.** On a pool or `@[async]` task both messages trap (`noThreadHandle`): its thread belongs to the pool. So does `nativeHandle` of a `NativeThread` declared without a value.
- **`Thread current` must be written there.** A stored `ThreadId` only identifies a thread, so `home nativeHandle` is `sema.invalidThread`.
- **It's a real handle**, never the pseudo handle of `GetCurrentThread`, so another thread can use it. Threads that C code started have one too.
- **`NativeThread`** is made on first use, as `File` is. It's shareable, because nothing changes it, and has no `copy`.
- **Never close or misuse a handle you didn't duplicate yourself:** `CloseHandle` on one, `TerminateThread` and `SuspendThread` break the runtime.
- **On Linux and macOS** the handle is the thread's `pthread_t`. A `NativeThread` holds the same one, and keeps it valid after the thread has ended, as the task does. That's only for threads bob started: a thread of C's (or the main one) has a handle until it ends, even in a `NativeThread`. Never join or detach one.
- **Hosted only** (`sema.platformHosted`), and not in compile-time code (`sema.invalidThread`).
- **Runtime:** `bobTaskNativeHandle`, `bobThreadNativeHandle`, `bobNativeHandleDuplicate`, `bobNativeHandleCheck`, `bobNativeHandleClose`. The current thread's handle is in fiber-local storage, whose callback closes it when the thread ends. A bob DLL that's unloaded closes the ones it gave out.

**Thread-local variables** (P26-04, 2026-12-27): each thread has its own.
```bob
@[threadLocal] scratch: array of: uint8;
@[threadLocal] hits := 1;
```
- **At unit level or in a namespace**, with a type, a value or both, as a local's declaration (the same defaults and inference). On a local it's `sema.invalidThreadLocal`; other attributes are `sema.invalidAttribute`.
- **It stays inside its unit.** In an `interface` section it's `sema.invalidThreadLocal`: export messages that use it.
- **Made on first use, on each thread.** The value is worked out where a thread first reads, changes or assigns the variable, so also before a first plain assignment. It can't fail (`sema.unhandledFailure`, `sema.entryCantFail`).
  - A variable that needs itself to be made is `sema.threadLocalCycle`. Through a message that's an error only when the type is inferred; with a written type it traps if it happens (`threadLocalCycle`).
- **It behaves like a field:** read, assigned, changed in place (`scratch add: 1`, `place.x := 3`), and not narrowed by a `nil` check. It has no address (`sema.invalidAddress`), and a pattern can't assign it (`sema.notAssignable`).
- **Its type must be shareable** (`sema.notShareable`), so plain objects and blocks aren't allowed. Otherwise a message of a `@[shareable]` object could leave one of the object's own objects in a variable, for its thread to use outside the turn.
- **Released when the thread ends, newest first.** Each value goes after those that were made later, so one that used another to be made goes before it.
  - A task on its own thread releases them before `wait` returns, and before COM closes.
  - A pool's worker keeps its values from one task to the next. The default pool's workers release theirs after `main` returns, those of a `TaskPool` when the pool goes.
  - The main thread's go after `main` returns. If a task is still running then, only the main thread's are released.
  - A `destroy` that uses a variable already released makes it again, and it's released after. One that goes on without end traps after 1000 (`threadLocalCycle`).
- **`@[noalloc]` code can't use one** (`sema.noalloc.allocates`), since any use may be the thread's first.
- **Compile-time code** can't name one (`sema.invalidThreadLocal`). A message it calls can use one: each compile-time run starts afresh.
- **Threads that C started** have their own values too, released when the thread ends ("Threads that C started" below).
- **Hosted only** (`sema.platformHosted`).
- **Inside:** each variable has a hidden message, its maker, whose body is the declaration and a `return` of it (`ThreadLocalInfo`). Uses are in `SemanticModel::selfFieldRefs`.
- **Runtime:** `bobThreadLocalValue` (`core/threadLocals.cpp`) looks the variable's slot up in the thread's table.

**Threads that C started** (P30-02, 2026-12-27) may call bob: a `CreateThread` body, a callback on a system thread pool, or a host that uses a bob DLL from several threads. There's nothing to write.
- **Every way in from C registers the thread:** `@[extern: "C"]` exports and blocks that became a `cFunction`. The thread gets its own heap, `@[threadLocal]` values and failure trace. On a thread that's already known this is one look-up, and it leaves the C error (`GetLastError`) alone.
- **It stays registered until it ends**, not just for the call, so its `@[threadLocal]` values are there in the next one. At its end they're released and its heap goes to the next thread that needs one.
  - Windows ends the thread meanwhile, so a `destroy` that runs then shouldn't wait for another thread.
- **A C library's own clean-up may call bob** as a thread ends, before bob's or after it: a fiber-local storage callback on Windows, a `pthread_key` destructor on Linux and macOS. After it, the thread is registered again, with new `@[threadLocal]` values, and those are released too. That also goes for a thread that bob started, once its task is over. Fixed 2026-12-29: on such a thread it used state that had gone, and on Windows late values were never released.
  - Not released: values made so late in a bob DLL loaded from bytes, which Windows doesn't tell of a thread's end, or by Linux destructors that call each other on for ever (glibc goes round them 4 times at most).
- **What it may do** is what any thread may: start and wait for tasks, and send to `@[shareable]` objects.
- **Nothing waits for it.** If it's still there when `main` returns, its values aren't released, and there's no leak report.
- **When a host unloads a bob DLL,** all threads' values are dropped without being released, as no code of the DLL may run on them any more.
- **On Linux and macOS** the thread is a `pthread_create` one, and it's cleaned up by the time `pthread_join` returns.
- **Before P30-02** such a thread used the main thread's heap and values without a lock, which corrupted memory when both ran.
- **Hosted only.** A freestanding program has one thread.
- **Runtime:** `emitCThunk` starts each entry with `bobThreadEnter`; `attachThread` and `detachThread` are in `core/tasks.cpp`. `bobThreadMain` marks the main thread. The end is noticed through fiber-local storage, or a `pthread_key` destructor on Linux and macOS (`platformThreadRoom`). Windows runs its callbacks once, so what a later one makes is cleaned up at `DLL_THREAD_DETACH`: a program has a TLS callback for that (`win64Start.cpp`), a DLL its entry.

**Executors** (P30-01, 2026-12-27). An executor is a name for the one thread that does some work, such as the UI thread.
```bob
@[executor] ui;                                          # at unit level; may be in an interface or a namespace
@[runsOn: ui] msg redraw { … }                           # runs only on ui's thread
@[runsOn: ui, async] msg rename: (t: string) { … }       # can be sent from anywhere
ui run: {                                                # this thread is `ui` for the length of the block
    { async self rename: "done"; ui stop; } start;       # a worker: the rename waits for `ui`
    ui runUntilStopped;
};
```
- **`ui run: { … }`** makes the running thread `ui`'s and answers the block's value. The block is inlined. On every way out, a failure included, the work still waiting is done first, in order; then `ui` has ended. It can be run again later, by any thread. A second `run:` while one hasn't ended traps (`executorBusy`).
- **`ui runUntilStopped`** does the work sent to `ui`, first come first served, and sleeps in between, until `ui stop`. A default-pool worker that sleeps here is replaced, as in `wait`.
- **`ui stop`** can be sent from any code. It's remembered until a `runUntilStopped` ends by it, or the `run:` does. After `run:` has ended it does nothing; before the first one it traps.
- **A loop of the program's own**, such as Win32's: `ui run: { loop } wakeWith: { wake }`.
  - The `wakeWith:` block runs on whichever thread sent work when nothing was waiting, and at a `stop`. It's checked like a started block (it copies what it captures, which must be shareable), and has no parameters and no answer. It should only wake the loop, with something like `PostMessageW`.
  - The loop then sends `ui runPending`, which does the work that was waiting when it was sent, and answers `false` once `ui` was stopped. If more came meanwhile it wakes the loop again rather than keep it.
- **`@[runsOn: ui]`** goes on a unit's own messages, `@[static]` ones, and messages that extend a value type. `sema.invalidRunsOn` elsewhere: `main`, C functions, interrupt handlers, Platform hooks, compile-time messages, and one message of an object (mark its class). An override runs on the same executor as what it overrides (`sema.overrideMismatch`).
- **A plain send of such a message needs code known to run on `ui`** (`sema.wrongExecutor`): another `@[runsOn: ui]` message, or the block of `ui run:`. So do `runUntilStopped` and `runPending`.
  - A started block, a `wakeWith:` block and a block that became a `cFunction` run elsewhere, so they know nothing. Any other block counts as the code around it, because blocks can't leave their thread.
  - Such a block may still be kept and run after `run:` has ended, so a send from a block that isn't inlined is also checked when it runs (`executorNotRunning`).
  - Code can be on two executors at once, with one `run:` inside another. `ui run:` in code known to run on `ui` already is `sema.wrongExecutor`.
- **An `async` send** goes from anywhere and queues the task for `ui`; one from `ui`'s own thread waits its turn too. While no thread runs `ui` it traps (`executorNotRunning`), naming the message and the executor. Values crossing are checked as for any `@[async]` message.
- **Waiting on `ui` for a task queued for `ui`** could never end. `(async self m) wait` is `sema.waitOnOwnQueue`; the rest traps (`waitOnOwnQueue`). `isDone` and `wait: (0 seconds) ifTimedOut: { … }` are fine.
- **`ui assume: { … }`** runs its block, inlined, as code on `ui`, and answers its value. It traps if the running thread isn't in `ui run:` (`executorNotRunning`). It's for code that C calls back on the right thread, such as a window procedure.
- **`@[threadLocal]` values** stay with the thread from one task to the next.
- **The name** is no value: it can't be stored or passed. `@[noalloc]` code can't send one anything but `assume:` (`sema.noalloc.unknownTarget`), and compile-time code can't use one at all (`sema.invalidThread`).
- **Interfaces** write `@[executor] ui;` and `@[runsOn: shapes.ui]`. An exported message's or class's executor must be exported too (`sema.privateInInterface`). A class's messages don't repeat it. Changing what a message or class runs on breaks programs built with the old version (`sema.breakingChange`).
- **Hosted only** (`sema.platformHosted`).
- **Compiler and runtime:** `ExecutorInfo`, `MessageInfo::executor`, `analyzerExecutors.cpp` (`checkExecutors` walks the unit when it has no other errors). Each executor is one global, `bob.<unit>.executor.<name>` (`BobExecutor`), which the unit that declares it defines. `core/executors.cpp` has the queue.

**`@[runsOn: ui]` classes** (P30-01, 2026-12-27). Only `ui`'s thread uses the objects, so they need no turns or locks, but any thread may hold and pass them.
```bob
@[runsOn: ui] class Label {
    public { title: string; }
    msg destroy { … }                                    # always on ui
    @[async] msg rename: (t: string) { title := t; }     # can be sent from anywhere
}
```
- **Every message** of the class runs on `ui`: instance and class-side ones, `init`, `destroy`, and messages extending it. Not its C functions and compile-time messages. Writing `@[runsOn: ui]` on one is allowed and changes nothing; another executor is `sema.invalidRunsOn`.
- **Subclasses** run on `ui` too, written or not; another executor on one is `sema.invalidRunsOn`. A class may add `@[runsOn:]` to a superclass without one, and override its messages.
- **Not** on a protocol, or with `@[shareable]` (`sema.invalidRunsOn`).
- **Elsewhere** (code not known to run on `ui`) only `async` sends reach an object. `sema.wrongExecutor` for a plain send, inherited and generated messages included, for its fields, and for making one, also as a field's first value or through a class value.
- **The class counts as shareable**: its objects can be passed to tasks, captured by started blocks and kept in `@[threadLocal]` variables. Comparing two references with `=` is fine anywhere.
- **Seen as a protocol, or a superclass without the executor**, an object no longer says where it runs.
  - Only code on `ui` can turn one into such a type, in any way: an argument, an assignment, an element, a common type of two values, `supports:`.
  - What the class implements or overrides is then checked as it runs, as are `perform:`, construction through a class value or reflection, and a `ui` object that a field of another class starts with (`executorNotRunning`, `'Label name' needs the executor 'ui'`).
  - A message the superclass implements and the class doesn't override isn't checked, and neither are the superclass's own fields. Such a reference can't go to another task unless the superclass is itself shareable, but it can be kept until after `run:` has ended.
  - Reflection leaves the class's fields out, as for `@[shareable]`.
- **The last reference** may go on any thread. `destroy`, and the release of the fields, still happen on `ui`:
  - on `ui`'s own thread, at once;
  - elsewhere while a thread runs `ui`, as work queued behind what's there, so `weak` references are nil already but `destroy` runs a little later;
  - while no thread does, where it is. A `ui run:` that starts meanwhile waits for it.
- **Variables that a stack block reads** live until their message returns (see "Captured variables"), so in `main` such an object can outlast `run:`, and is destroyed after it.
- **Runtime and codegen:** `BobClass.destroy` is a wrapper that calls `bobExecutorDestroy`. Vtable slots that come from a superclass without the executor, witness slots and method tables hold a thunk that calls `bobExecutorRequire` first.
- `--explain-effects` ends a message's line with `runs on 'ui'`; hover says it for messages and classes.
- **Generic blocks** (§ Generics):
  - `generic [T: type] { @[runsOn: ui] class Pane { … } }` puts every class made from it on `ui`. If the block is exported, `ui` must be too (`sema.privateInInterface`).
  - A block's code is checked on its own, used or not, and in each class or extension made from it, where `T` may be a class that runs on `ui`.
  - A generic class or extension that isn't on `ui` can hold `ui` objects, but not send them plain messages, even from code on `ui`: `labels total`, where `total` sends each element `rank`, is `sema.wrongExecutor` at the send.

**`Duration`** is a built-in distinct `int64` of nanoseconds.
- `n nanoseconds`, `n microseconds`, `n milliseconds`, `n seconds` work on any plain integer (not a subrange or a distinct type) and trap on overflow.
- `d asNanoseconds` gets the `int64` back.
- As a distinct type it mixes only with itself.

**Runtime.**
- A compiler-generated thunk calls the block and stores its result in the task. Completion is a word in the task (`Signal`).
- **Waiting** (`core/waiting.h`): every wait, for a task, a turn, a lock, a `Semaphore`, or work for a pool or executor, is on a word in memory. A thread spins for up to 5 µs, then sleeps (`WaitOnAddress`; a futex on Linux, `os_sync_wait_on_address` on macOS), and the one that changes the word calls the OS only when somebody sleeps there. On one processor nobody spins. No task, pool or executor has a kernel object of its own. A timeout is measured with the monotonic clock and never ends early; it's rounded up to milliseconds.
- **The default pool** (`bobTaskStart`): one worker per processor, started on the first `start`.
  - Idle workers sleep until a task is queued, and take them first in, first out. At most two of them spin at once.
  - "Per processor" counts those the process may use (its affinity), not all the machine has.
  - When a worker sleeps in `wait`, the pool adds a worker if fewer than one per processor would be left running. Surplus workers leave after their next task.
  - `group start:` and `@[async]` sends use the pool too, unless the group or the task names a `TaskPool`.
- **`startOnNewThread`** (`bobTaskStartThread`, `bobTaskStartThreadWith` with options) creates one thread for the task, which ends with it, and traps if it can't.
- Once a task has started, the allocator and method caches take a lock, which spins briefly and then sleeps. Reference counts are atomic already.
- At exit, the runtime lets finished tasks complete their last release, and skips the leak report if any task is still running.
- Freestanding programs have no threads: `start` runs the block in place, so `wait` finds it done.

## Extensions (design §4.8)
`extends T { msg … }`, where T isn't a class of the same unit, adds messages to T. A class of the same unit takes its extensions as its own messages (see Classes).
- **T must be one of:**
  - a class of an imported module;
  - a record (not a `@[union]`), an enum, with payloads or not, a distinct type or subrange, or an opaque handle;
  - `bool`, an integer or real type, `char` or `string`.
  
  Anything else is `sema.cannotExtend`, which also covers protocols of other modules. Containers are extended in a generic block (§ Generics). Aliases resolve first. An unknown name is `sema.unknownType`.
- **Members** are instance messages and `@[static]` messages. These are rejected with `sema.cannotExtend`:
  - binary selectors;
  - `init` (and `init:…`) and `destroy`;
  - `@[extern]`, `@[interrupt]` and `@[compiletime]` messages.

  `@[override]` is `sema.nothingToOverride`, and a message without a body `sema.missingBody`.
- **`implements P`** on an extension of an imported class or a value type is `sema.cannotExtend`.
- **Clashes:**
  - A selector T already understands is `sema.extensionClash`. The check covers:
    - fields and accessors, the setter `x :=` included, and an imported class's private fields, though the extension can't see them;
    - the class's messages (inherited and protocol defaults included);
    - for a `@[static]` message: the class's constructor keywords (any keyword selector made of field names), the record constructor, `new`, and an enum's members;
    - `meta` on every type; `class`, `copy`, `isOnStack` and `supports:` on a class; `address` on a value type; `printString` where T has it;
    - the [built-in messages](#built-in-messages) of T's kind (string views and predicates, numeric conversions `asX`, `max:`, `to:do:`, the duration units, enum `value`/`ordinal`/`succ`/`pred`/`name`, `fromValue:`…).
  - The same selector from two extensions of T is `sema.redeclared`.
- **Inside an instance message:**
  - `self` is the receiver, of type T.
  - In a record extension, bare field names read `self`'s fields. Assigning one, or `self`, is `sema.assignToReadOnly`: `self` is a copy, unless the message is `@[mutating]` (next section).
  - In an imported class's extension, bare names reach its public fields (read and write). Private fields aren't visible.
  - In a `@[static]` message, `self` is T's class side (`self unit`, `self square: 2`).
- **Sends:**
  - An instance message is a direct call with the receiver passed as self: `SendKind::extensionCall`, operandType T. A value type is passed by value, a class as its reference.
  - A class-side message is a `classStaticCall`.
  - Extension lookup comes before the built-in messages. The clash rule makes the order unobservable.
  - Lookup uses the receiver's exact type, then the superclasses for classes. An untyped integer literal is an `int32` (`5 squared` needs `extends int32`).
- **Symbols:** `bob.<unit>.ext.<T>.<selector>`, with `.class.` for class-side messages.
- **Modules:**
  - Exported extension messages are written to the interface as `extends <T> { … }`, with T qualified (`extends textkit.Span`).
  - Their parameter and result types, and T itself, must be interface types (`sema.privateInInterface`).
  - Extensions in `implementation` are private to the module.

## Generics (docs/bob-proposal-generics.md)
The rules. [generics.md](generics.md) explains them with diagrams, and compares them with C++, Swift and Rust.

A class in a `generic [T: type] { … }` block (grammar.md § Generic blocks) isn't analyzed itself. Each `Vector of: int32` makes an ordinary class from a copy of its syntax tree; escape analysis and reference counting know nothing of generics, and code generation only that another module may make the same class (In modules, below).
- **Filling in.** One type, or a list in brackets with one item for each blank, in order or by name (all or none). A tuple says so: `Delegate of: tuple [sender: View, at: Point]`. Without the word, a generic with one blank answers "'Delegate' has one blank; to fill it with a tuple, write 'tuple [sender: View, at: Point]'", with a fix-it. The analyzer reports that one, so if the file has syntax errors too, `bobc --fix` needs a second run. Mistakes, and a generic's name without `of:`, are `sema.genericArguments`.
- **Names.** What fills in a blank is looked up where the `of:` is written. In the copy, `T` is an alias of that type (`GenericCopy::blanks`), found before any other name.
- **When.** All uses in the unit, and in the copies they make, are filled in once declarations are collected, before unit-level messages are declared and classes resolved, so a copy goes through every phase as other classes do (`Analyzer::fillInGenerics`).
- **Node ids** (results are stored by them): the unit's start at 1, imported interfaces' at 2^24 one after another, the analyzer's own nodes at 2^30, copies at 2^31 (`SemanticModel::copiedNodes`).
- **One class per set of types** in a unit, however they're written: `Pair of: [int32, string]` and `Pair of: [V: string, K: int32]` are one class, and an alias counts as what it stands for. The key is `typeIdentity`. Two units share it if the block is in a module's interface (below).
- **The class's name** is what a program would write: `Vector of: int32`, `Vector of: [Vector of: n.Date]`. Errors, reflection (`c name`) and the debugger's call stack show it; as a type in the debugger it's `Vector<int32>`, which Natvis and C++ expressions can read (records and enums too: `Span<int32>`). Types of namespaces and imported modules are written with where they're from; the blanks are in the block's order, without names.
- **A bare name in the block**, of the class itself or another class of the same block, means "with the same blanks": `class Node { public { value: T; next: Node?; } }`. Anywhere else it's `sema.genericArguments`.
- **Inheriting.** `class Scores inherits Vector of: int32` and, in a generic block, `class Stack inherits Vector of: E`. The usual rules hold: a message that replaces an inherited one says `@[override]`, and the superclass is in the same module. `implements` takes a filled-in protocol too: `class Three implements Source of: int32, Named`.
- **`T?` is `T` when an optional fills in `T`**: `first -> T?` of a `Vector of: int32?` answers `int32?`. So a nil answer can't say whether there was no value or the value was nil; a class that needs the difference offers `count` or `isEmpty`. Only a blank's own name does this: `Maybe?`, where `Maybe` is an alias of `int32?`, is still `sema.invalidOptional`.
- **Limits.** `sema.genericTooDeep`: classes that need one another more than 50 deep (`Loop of: T` holding a `Loop of: [array of: T]`), or more than 1000 types in a unit. It's reported once.
- **Records and enums** go through all of this as classes do: `record Span { from: T; to: T; }`, `enum Found { at: T; nothing; }`. A copy is an ordinary record or enum named `Span of: int32` (`GenericCopy::record`, `enumInfo`; `copyOf` gives any type's copy), and prints as that: `Found of: int32 at: 5`.
  - **What a record holds is checked when it's filled in.** `Span of: string` is `sema.referenceInRecord` at the use, and `Span of: [pointer to: int32]` is `sema.invalidElementType`. In the block, a field may be a `T` or an enum that carries one, and `s: Span;` needs no value there, since a record starts as zeros. An enum whose first member carries a `T` has no default there.
  - **Making values** outside the block says which one: `(Span of: int32) from: 1 to: 2`, or `Ints from: 1 to: 2` with `@[alias] type Ints := Span of: int32;`. `Span from: 1 to: 2` is `sema.genericArguments`. In the block, a bare `Span` or `Found` has the block's own blanks.
  - **Inheriting:** `record Wide inherits Span of: int32`, and `record Three inherits Span` in the block.
  - **Containing itself** (`sema.recursiveRecord`, `sema.recursiveEnum`) is reported in the block, used or not.
  - **In an interface,** an exported constant can't be or hold one (`sema.privateInInterface`): its value would be written out there, which isn't done for these. Filled-in records and enums can cross a bob DLL, as they're only data.
- **Requirements.** A type fits a blank if it has every message in the block's `requires T { … }` with those types; it declares nothing. "Has" is decided by checking a send of the message to a parameter of that type, so numbers, records with `extends`, enums and public fields fit too, a record's as well (below). The answer must be the same type (any, if the requirement has none). A message that can fail, is `@[mutating]`, `@[async]` or private doesn't fit, nor does one of bob's own that changes its receiver, such as `incr` or an array's `add:`; the error says which it is. A type that doesn't fit is `sema.genericRequirement` at the use, once for each set of types.
- **A record's field meets a requirement** (GN13, `Analyzer::requiredField`) for a message with its name, no arguments and its type: `requires T { msg start -> int32; }` takes `record Run { start: int32; }`, and `S of: int32` with a `start: T`. In the copy, `value start` reads the field.
  - It's for reading only. A record doesn't meet a required setter (`msg start := (n: int32);`), as a class with that public field does, and a block with `value start incr` can't be filled in with one (`sema.notAssignable` at the use).
  - Only the blanks' own code reads a field this way. For a record named in the block, or outside one, `run start` stays `sema.unknownMessage`; it's written `run.start`.
  - A tuple's elements don't count, and a `@[union]`'s fields don't either, since reading them is `unsafe`.
- **`@[weak]` and `@[unowned]` on a blank** (GN12, `Analyzer::refuseHeldBlank`): `@[weak] target: M?;`, `@[unowned] owner: M;`, on a class's field or a variable, with the usual rules (Weak and unowned references).
  - Only a class can fill in such a blank, a protocol included. Anything else, an optional of a class too, is `sema.invalidOwnership` at the use, once for each set of types: "'Listener' holds 'M' weakly, and 'int32' isn't a class"; for `@[unowned]`, "holds 'M' without owning it".
  - When another generic passes its own blank on (`Listener of: E`), it's checked where that one is filled in: "'Outer of: int32' can't be made: it needs 'Listener of: int32', and there …".
  - A generic record's field can't have them, as no record holds references.
- **`requires` with a class** (GN11): `requires M: View { msg text -> string; }`. `M` is `View` or a class that inherits it, and has the listed messages too.
  - **At the use** both are checked: "'Rows' needs a 'View', or a class that inherits it, and 'int32' isn't one", or what's missing, as for any requirement (`sema.genericRequirement`). `View?` doesn't fit. When another generic passes its own blank on, that one needs `requires E: View { … }`, or a class that inherits `View`, and the messages.
  - **In the block** an `M` is a `View`: it goes where a `View` or one of its protocols is expected, and has what `View` offers there (messages, public fields, extensions' messages, `supports:`, `case` over classes). A `View` isn't an `M`, but `view supports: M` and a `case` entry `M:` find out. Of the same blank in two blocks, neither is the other.
  - `M` itself takes no messages (`sema.notRequired`), can't be inherited (`sema.invalidBase`) or left without a value (`x: M;` is `sema.missingInitializer`), as `M` may need values to be constructed. A `Class of: M` does what a `Class of: View` can, for every class below `View`.
  - **What `View` has already may be listed.** It asks for nothing more, so `View` can fill in `M` when that's all there is. Listing a message of `View`'s with other types is `sema.invalidRequirement` ("no class that inherits 'View' fits: …").
  - `requires M: View;` and an empty list are `sema.invalidRequirement`: `M` would do no more than a plain `View`.
  - Only an ordinary class can be named, abstract, `@[open]` or imported ones and an alias of one included. A protocol, a record, a generic class (filled in or not), another blank and bob's own classes are `sema.unsupported`; anything else is `sema.invalidRequirement`.
  - In an `interface`, `View` has to be there or imported (`sema.privateInInterface`), and importers fill the block in with classes of their own if `View` is `@[open]`.
  - **How:** while the block is checked, `M` is a class of its own that inherits `View` (`ClassInfo::blankNumber`, `SemanticModel::blankClasses`, `Analyzer::resolveBlankClasses`), so the usual rules for classes apply. The listed messages that `View` lacks are sent as any blank's are (`checkBlankSend`). In a filled-in copy, `supports:` and `case` don't report what's always or never true for that one type (`isInFilledCopy`).
- **A blank as a key** (GN10, `Analyzer::missingForKey`): a `K` can be a hashtable key, a set element and the argument of `includes:` when its `requires` lists both of these, in classes and in `extends` (`extends set of: K`, `extends hashtable keys: K values: V`) alike. So can a tuple that holds one.
  ```bob
  requires K {
      msg = (other: K) -> bool;
      msg hash -> uint64;
  }
  ```
  - If one is missing, or listed with other types, it's `sema.invalidKeyType`, which says what to list: "'K' can be a key only if 'requires K { … }' lists 'msg hash -> uint64;'".
  - **Listing both asks for a type that can be a key** (see [`hash`](#hash-gn10)), whether or not the block uses it as one. Anything else is `sema.genericRequirement` at the use: "'Cache' needs 'K' to be a key, and 'Conn' can't be a key; …". A class or a record can't be one, even with a `hash` of its own. Listing only one of them asks for just that message.
  - When another generic passes its own blank on, that one needs both too.
  - Listing `=` doesn't declare it: declaring `=` on a type stays `sema.reservedSelector`. As with any message, the block has only what's listed, so `a <> b` needs `<>` in the list too.
  - With `requires M: View { … }`, `M` is a class and never a key.
- **A blank's name is the blank's alone** (GN9, `Analyzer::checkBlankNames`, `sema.invalidBlankName`), for types and values, with no exceptions:
  - It can't be a built-in type's name, that of one of the unit's own types, or that of a type in the block: "'int32' is already a type; choose another name for the blank, such as 'T'". A type in a namespace doesn't clash, nor does one from another module: a new type there would break the units that import it.
  - Nothing in the block is declared with it: a field, an enum member, a message (any part of its selector, so `at:size:` where `size` is a blank), a message or block parameter, a variable (by `:=` or a pattern too) or a loop variable, also in `requires`: "'size' is a blank of this generic block; choose another name".
  - Sending another type's message with that word in it is fine (`buffer at: 0 size: 4`), and so are a tuple's labels.
  - It's checked first, in the unit that has the block. A block that breaks it gives no other errors, and nor do its uses.
- **The declaration.** One `requires` for each blank, no attributes, bodies or repeated messages (`sema.invalidRequirement`, `sema.redeclared`).
- **A block is checked once, on its own**, used or not (`Analyzer::checkBlocks`, analyzerRequirements.cpp). A separate analysis of the unit with its own `SemanticModel` fills each class in with its own blanks, as types of `TypeKind::blank` (or classes, below `requires` with a class), and is then thrown away or, for tools, kept apart: code generation never sees one. If a block has errors its uses report none. It also finds the uses that don't fit. Units that neither have generic blocks nor import any skip it; elsewhere it adds about 5% to compiling.
- **What a block may do with a `T`:** send what `requires` lists, store, assign, pass and return it, and use `T?`, tuples and containers of it. Anything else is `sema.notRequired`, or the usual error for a type that can't do it. Since not every type has a default, `x: T;` and a private field without an initializer are `sema.missingInitializer`; a public field must be passed when constructing. A `T` can't be captured by a started block. It can be a hashtable key or a set element if `requires` says so, and held `@[weak]` or `@[unowned]` (above).
- **Errors are at the use, never inside a copy.** Some things a block can't promise for every type: a container of a type aligned too widely for it; `[x]` where `x` is a `T?` known to hold a value and `T` is optional; `@[noalloc]` and `@[stack]`, which depend on what the type holds and its messages do. They're reported where the unit fills the class in: "'Stack of: Wide' can't be made: it needs 'Vec of: Wide', and there …", with a note at the block's code. There's one for each class, the first problem found. Warnings about a block's code are given once, in the block.
- **How an error finds its use:** every `SourceRange` in a copied tree has the copy's number (`SourceRange::copy`, set by `cloneTree`), so any phase can report as usual; `reportCopiesAtUses` turns those errors into ones at the use, after analysis and after running compile-time code.
- **Expressions** (P32-01, `Analyzer::isTypeMessage`). A type message in parentheses means what an `@[alias]` for that type means: `(Box of: string) v: "x"`, `(Found of: int32) nothing`, `x supports: (Tile of: int32)`, a `case` entry `(Tile of: int32): { … }`, and `(Box of: int32)` alone is the class itself.
  - It holds for generic types, by a qualified name too, and for bob's own: `array`, `dictionary`, `hashtable`, `set`, `slice`, `port`, `Task` and `Class`. Not for `pointer to:` and subranges, which can't have an alias either.
  - **The first word decides.** It's a type if it names a generic type or is one of bob's words, and no field in scope has that name (a variable can't). Anything else is an ordinary message: `(Asked of: 3)`.
  - **Without the parentheses** it's `sema.genericArguments`, and `bobc --fix` adds them: `Box of: string v: "x"` → `(Box of: string) v: "x"`. There's no fix when it isn't clear where the type ends (`Box of: array of: int32`).
  - A generic class has no `new`, as no class has: pass the public fields, or declare `x: Vector of: int32;`.
- **Sizes.** `bobc --explain-generics` (driver/explainGenerics.cpp) writes a line for each filled-in class and extension: the unit's first use of it, and the bytes and functions it has in the unit's object file, largest first, with the unit's total. It's measured, so it counts what's left after optimizing. Code that was inlined counts where it went, and the up to 15 bytes that align the next function count too. Classes' tables aren't counted. A class shared with other units is in each one's report, and the linker keeps one.
- **Tools** (step 10) keep the separate analysis (`AnalyzeOptions::forTools`, `SemanticModel::blockModel`) and answer from it for places inside a block: [tooling.md](tooling.md#references-and-the-symbols-behind-them), "Generic blocks".
- **Value parameters** (step 6): `generic [T: type, size: int32]`, filled in with `RingBuffer of: [Packet, 64]`. The type is a whole number (a subrange too), `bool` or an enum whose members carry nothing (`sema.invalidGenericValue`). In the copy, `size` is a constant that's already evaluated (`GenericCopy::values`), so later phases see nothing new. Nothing else in the block can have its name (above).
  - Equal values make one class, however they're written: `Ring of: [int32, 4]` and `Ring of: [int32, SIZE]`. The class's name has the value: `Ring of: [int32, 4]`, `Week of: [Day tue, true]`.
  - The value must be a constant in a type (see Arrays, "Constants in a type") that fits the parameter's type: else `sema.genericArguments`, or `sema.literalOutOfRange`.
  - **While its block is checked on its own, a value isn't known.** A subrange whose bounds use it then counts as wide as an array's index may be, and all unknown values count as equal. So what's wrong for some values only is an error at the use: a size of 0 (`sema.emptySubrange`), `a at: 4` when the size is 4.
- **In modules** (step 7). A block in `implementation` is the module's own. One in `interface` can be filled in by importers, by its plain name or `containers.Vector of: int32`, and what's filled in can be in other interfaces.
  - **The interface file carries the block's source** as written, comments too, and the module's `use` lines, so the fingerprint covers them: a change inside a block recompiles importers. The module's `@[overflow:]`, `@[reflect:]`, `@[noalloc]` and `@[contracts:]` go with it as attributes of the block, and hold wherever it's compiled. The header's `lines:` has each block's line in the source, outside the fingerprint; failure reports, error traces and the debugger give places in the module's source (`placeOf`).
  - **Names** in the block mean what they mean in its module (`homeOf`, `LookupScope`), whatever the importer declares or imports. So its code can use only what's in the interface section or imported: a private name or message is `sema.privateInInterface` when the module is compiled.
  - **One class** (`ClassInfo::isShared`). Each unit that uses `Vector of: int32` compiles it, under symbols with the block's module in them (`bob.containers.Vector of: int32.push:`), and the linker keeps one (link-once, and in a COMDAT where the object format has them, so not on macOS). Compile the units with the same options, as `--make` does: which unit's code is kept isn't defined.
  - **A class of the unit's own.** It isn't shared if it's filled in with a type the unit doesn't export, or if a type meets `requires` only by an `extends` the unit doesn't export. Another unit's class of the same name is then a different one. It can't be in an interface (`sema.privateInInterface`).
  - **No inheriting there yet** (`sema.unsupported`): a class in an exported block can't inherit a class, and none can inherit it (`sema.closedClass`). Sends are compiled knowing every subclass, and another module could make one this unit never sees. `@[open]` lifts that for ordinary classes, not yet for these: on a class in a generic block it's `sema.invalidOpen`. A class in a block that isn't exported can inherit an imported `@[open]` class. Protocols are fine.
  - **Errors** at an importer's use end with the place in the module's source instead of a note. Uses are checked against `requires` as the module's own are.
  - **DLLs.** A bob DLL can export a block, but its interface can't have a filled-in class (`sema.privateInInterface`): each side of the DLL would have its own.
- **Extensions** (step 8, analyzerGenericExtensions.cpp): `extends array of: T { msg largest -> T? { … } }` in a block adds messages to every array whose elements fit `requires`.
  - **What can be extended:** `array of: T`, `dictionary of: T`, `hashtable keys: string values: T`, `set of: T` and generic classes, records and enums, `Vector of: T` (or `Vector` in its own block), with blanks anywhere inside: `array of: T?`, `array of: tuple [name: string, value: T]`. Not `T` itself, nor a type without a blank (`sema.cannotExtend`). A blank that is a key or a set's element needs `=` and `hash` in `requires` (above).
  - **The receiver fills in the blanks.** An object of a subclass gets its superclass's messages.
  - **Arguments fill in the others** (step 9, `inferBlanks`): in `generic [T: type, R: type] { extends array of: T { msg map: (change: block { T -> R }) -> array of: R { … } } }`, `jobs map: { [j] return j title; }` gets `T` from `jobs` and `R` from what the block returns. Arguments are matched with the parameters' types as the receiver is with the `extends` type. Only as many as it takes are looked at, those that say most first: values, then blocks whose parameters' types are known by then, then bare literals, which adapt to the rest (`a both: 1 and2: big` with an `int64` `big` is `int64`). How the result is used afterwards isn't looked at.
    - A block written there may leave out its parameters' types if other blanks give them, and has to answer through `return` as any block does (`sema.missingBlockValue`).
    - An argument that doesn't say (`nil`, `[]`, another type) is `sema.genericArguments` at the argument. Afterwards the arguments are checked against the filled-in message as usual, so two that disagree are `sema.typeMismatch`.
    - Each set of types is a copy of its own, so one type can have `map:` several times (`GenericCopy::isFromArguments`; `extensionOf` leaves those out, and only the send that filled in the blanks finds them). Their symbols end with the copy's number.
    - A blank has to be in the extended type or in a parameter of every message there: else `sema.genericArguments` at the message that lacks it.
  - **When.** The first send of one of its messages to a type copies the whole `extends` for that type (`copyExtension`); from there on it's an ordinary extension (§ Extensions), with the same rules: called directly, no `implements`, no replacing. That happens while messages are checked, so generic classes first needed there are taken through the earlier phases then (`finishLateClasses`). One that inherits a class the program already uses is `sema.unsupported`, because sends to that class may already be direct calls; naming it in the program (`@[alias] type Name := Stack of: int32;`) avoids it.
  - **Clashes.** A message the type already has is `sema.extensionClash`, as is one that a subclass of an extended generic class has. Two blocks that give a type the same message are `sema.redeclared`, at the later block, or at the send when neither is this unit's.
  - **A type that doesn't fit** is `sema.genericRequirement` at the send, once for each type: "'largest' needs 'rank', and 'Packet' doesn't have it".
  - **In modules** a block in `interface` is exported as source, as classes are. Its messages are compiled into each unit that sends them, as private functions; the linker doesn't merge them.
- A block in a namespace is `sema.invalidNamespace`.

## Messages that change a value (`@[mutating]`, phase 23)
```bob
extends Point { @[mutating] msg moveBy: (d: int32) { x := x + d; y := y + d; } }
extends int32 { @[mutating] msg double { self := self * 2; } }

p moveBy: 3;        # p changed
b.corner.x double;  # so did a field of a field
q := p moveBy: 1;   # q is p's new value
```
- **`self` is the receiver's own storage**, a variable or field of the sender, not a copy. Bare field names, `self.x := v` and `self := v` assign to it. `self := v` on any other `self` is `sema.assignToReadOnly`. A block in the message shares it.
- **Where the attribute goes:** an instance message of an extension of a value type. On a message of an object, a unit or a protocol, with `@[static]` or with `@[async]` it's `sema.invalidMutating`.
- **What can be sent one:** a variable, a field (of `self`, of another object of the class, of a record, or through a pointer), or an element of a fixed array of one of those. Anything else is `sema.notAssignable`, with the reason: a parameter, a loop variable or a block parameter, a constant, an answer of a message (except an accessor with a setter, below), an element of an array or hashtable, `self` in a message that isn't `@[mutating]`. So is an `@[atomic]` field, which would be read and written in two steps. The receiver's type must be exactly T: a handle whose *base* has the message is refused, since the variable would end up holding a base handle.
- **Through accessors** (P23-01b): `p position moveBy: 3` reads `position`, changes the value and sends `position:=` with it. The built-in messages that change a container or set (`add:`, `at:put:`, `swap:with:`, `remove:`, `removeKey:`, `removeLast`) work the same way: `bag items add: 3`.
  - `p` is evaluated once and kept alive, then the arguments are evaluated, and only then is the value read, changed and stored. So a change the arguments make to `p position` isn't lost.
  - **A generated accessor** changes the field in place, with no copy. **A hand-written pair** runs the getter and the setter once each. A container then has two owners while it's changed, so every `bag items add: 3` copies it: in a loop, build the container in a variable and set it once, or give the class a message that adds.
  - The setter is found as for `p position := v`: a message, an extension's, or a public field. Without one it's `sema.notAssignable`. So are: a getter or setter that can fail; types that don't fit; an `@[atomic]` field; and any `@[shareable]` object other than `self` in its own messages, since the read and the write would be two turns.
  - It works through several (`p area box width double`), when each value on the way has a setter. Only the accessor's own answer can be changed, not a part of it: `(p position).x double` is refused, like `(p position).x := 1`.
  - In a plain contract, changing an object this way is `sema.contractChanges`.
  - The model keeps the stores in `SemanticModel::writeBacks`: the accessor's node, and the synthetic setter send (null when the field is changed in place). `--explain-dispatch` prints the setter, and `rename` renames the getter and the setter together.
- **Setters on values:** `extends Size { msg width := (n: int32) { w := n; } }`, sent as `s width := 5`. The receiver must be something that can change, as for any `@[mutating]` message.
- **No result** answers the value after the change (D16), as `add:` does. Sending another one to that answer is `sema.notAssignable`.
- **A failure** leaves what was changed before it. Through an accessor, that much is stored with the setter before the failure is handled.
- **Order and sharing.** The receiver's place is worked out before the arguments. An argument that reads the same variable passes the value it had then: `f: s with: s clear` passes the old text. If the message changes the same variable or field some other way (through an object it's given), `self` sees it.
- **Blocks and tasks.** A block that uses `self` and may outlive the message is `sema.mutatingSelfEscapes`: the storage belongs to the sender. In a started block such a send to a captured variable is `sema.startedBlockAssigns`, like assigning it.
- **Contracts.** In a plain `pre` or `post` it's `sema.contractChanges`, unless it changes a local.
- **Effects.** The body counts as the sender's: one that assigns a string isn't `@[noalloc]`.
- **Narrowing** is kept: after `if n <> nil`, `n double` leaves `n` a value.
- **Code.** `self` is a pointer parameter (`LocalInfo::byAddress`, `MessageInfo::isMutating`), so once inlined `n double` is the assignment written out. A bit-field, a field of a `@[packed]` record and one behind a `volatilePointer` have no address to give: they're changed in a copy that is stored back when the message returns.
- **Interfaces** write `@[mutating]`. Debuggers show `self` as a reference.

### `incr` and `decr` (P23-02)
`n incr`, `n decr`, `n incr: 5`, `n decr: 5` change a number where it's stored. They're built in, and follow the rules above for what can be changed: variables, fields, fixed-array elements and accessors (`p count incr: 5`).
- **Numbers:** any integer, real or distinct number type (a `Duration` by a `Duration`). The amount is of the receiver's type. `n incr` is `n := n + 1`, with the same overflow mode (`@[overflow: …]`) and the same optimized code.
- **Integer subranges:** worked out in the base type, which the amount has too, and then checked against the bounds, as `pct := pct + 5` is.
- **Enums and enum subranges** go to the next or previous member, like `succ` and `pred`, and trap past the ends. `incr:` and `decr:` on one are `sema.unknownMessage`. Enums with payloads have no order (`sema.notOrdinal`).
- **`@[atomic]` integer fields:** one atomic step, exactly `add:` and `subtract:`. So it traps on overflow in every overflow mode, and answers the new value.
- **Elsewhere** the answer is the updated value too.
- `(xs at: i) incr` on an array or hashtable is `sema.notAssignable`; use `at:put:`.
- An extension can't add these names to a type that has them (`sema.extensionClash`). Records, classes and payload enums can have their own.
- **Code:** `SendKind::step`, with `+` or `-` in `op` (`Generator::emitStep`); on an atomic field, the lock operation `atomic add:` or `atomic subtract:`.

## Error handling (design §5.6 item 4, stages 1–2)
```bob
msg digit: (n: int32) -> int32 {
    if n < 0 { fail ParseError empty; }       # this message fails with ParseError
    return n;
}
msg sum: (a: int32) with: (b: int32) -> int32 {
    return (self digit: a) + (self digit: b);
    error { [e] return -1; }                    # every failure of the body comes here
}
x := p digit: n ifFailed { [e] 0 };            # one send, handled where it is
y := self risky ifFailed { return 1; };       # any failing send, unary and binary too
```
**`fail value;`** leaves the message with an error. A message fails if it has a `fail` that leaves it. What it fails with is the type of what it fails with. Nothing declares it.
- **Error values** are integers, enums (with or without payloads), subranges, `char`, `bool`, records, strings or objects: named types, so interfaces can write them. Anything else (optionals, containers, blocks, pointers) is `sema.invalidFailure`.
- **One type per message.** What leaves a message has one type. A second one is `sema.mixedFailure`, which asks for it to be converted, with the exceptions below. (Inside, its `error` section can receive several: see "Several types in one section".)
  - an untyped literal takes the type already in use;
  - a narrower number widens to it (`int32` into `int64`);
  - two classes become their nearest common superclass (`TimeoutError` and `RefusedError` fail as `NetworkError`).
- **Where a `fail` goes:** in the body of a message with an `error` section, to the section. Otherwise, including inside the section and inside `ifFailed { }` clauses outside the body, it leaves the message. In any block, inlined or not, it's `sema.failInBlock` (D4); a failing send inside an inlined block is part of its message. The body of a `for … in` over a class's `do:` runs through that `do:`, so a `fail` there is `sema.failInBlock` too, and a failing send there needs its own `ifFailed { }` (`sema.unhandledFailure`).
- **Payload enums (D9, P20-01a).** `fail LoadError status: n;` needs no parentheses. The message fails with the enum, never with one member, so every member is the same failure type, across overrides and protocols too. The payload is reference counted with the error: released when no handler binds it, moved to `[e]` when one does, and each `wait` of a failed task gets its own reference. An `@[async]` message's payloads must all be shareable (`sema.notShareable`). An enum that can hold a reference makes its message allocate for `@[noalloc]`, whichever member it fails with; one with plain payloads doesn't. Traces keep only source positions, never the error.
- `fail` ends a path like `return` does (for "returns a value on every path").

**A send that can fail must be handled** (`sema.unhandledFailure`, reported once per send even where the analyzer checks an operand twice, as in `(self f: 1) > 0`). There are two ways:
- **`ifFailed { [e] … }` after the send** (D8.2). It's a clause on the whole send in front of it, unary, binary or keyword: `p next ifFailed { … }`, `(a + b) ifFailed { … }`, `p load: f ifFailed { … }`. It isn't part of any selector, so a message may have an `ifFailed:` part like any other word.
  - Only a send can fail: after anything else it's `sema.cannotFail` ("only a send can fail"). `async x foo ifFailed { … }` puts it on the send that starts the task, which can't fail.
  - The old `ifFailed: { … }` is the parse error `parse.oldFailureHandler` (docs/grammar.md), with a fix-it.
  - The block is inlined. Its parameter is optional and has the error type (`[e: T]` must say that type). Its value stands in for the send's result, or it leaves on every path (`return`, `fail`, and in a loop `break` or `continue`). Where the result is an optional, `{ nil }` produces it (as does a `nil` arm of an `if` expression).
  - **E1 (design §3.5a, P19-01a).** The clause is either one value, `{ [e] 0 }`, or statements that leave. Statements followed by a value (`{ [e] log add: "?"; 0 }`) are `sema.clauseValueAfterStatements`: compute the value before the send, or in a message.
  - **A thrown-away value needs no stand-in.** When the send is a statement by itself, its value is unused, so the clause is statements that may carry on, as for a send with no result: `File readText: f ifFailed { [e] why := e; };`. The send then answers a zero value on that path (`Failure::discardsValue`).
  - It needs a block literal with at most one parameter (`sema.inlinedNeedsBlock`).
  - On a send that can't fail it's `sema.cannotFail`.
  - Inside a block that runs as its own function this is the only way.
- **The message's `error { [e] … }` section.** It takes every failure of the body, `fail` included, that isn't handled at the send.
  - Execution doesn't resume. The section stands in for the rest of the body: it returns the message's result or fails on (`fail e`, or a converted value). Falling off its end returns from a message without a result. A message with a result must return or fail on every path of the section (`sema.missingReturn`).
  - `e` (optional) is read-only and has the body's failure type, when there's only one. The section sees the parameters, `self` and fields, not the body's locals (`sema.undeclared`).
  - A failing send inside the section must have `ifFailed { }`, since nothing catches the section's own failures.
  - A section whose body can't fail is the warning `sema.nothingFails`.
- **A bare `fail;`** in an `error` section passes on the failure being handled (P20-03): `error { fail; }` is `error { [e] fail e; }`. In a `case` entry that names a type it passes on that type. It works in a contract's guard too (the `ContractFailure`), and is a "passes it on" step in the error trace.
  - Where the failure can still be several types it's `sema.errorTypes`, since a message fails with one.
  - Outside a section it's `sema.failValue`. That includes an `ifFailed { }` clause, even one inside a section, where it wouldn't be clear which failure is meant: write `fail e;`.
- **Several types in one section** (D9, P20-01b). The section receives every type its body fails with (`MessageInfo::sectionErrors`), so sends that fail differently need no conversion.
  - **`case e of { ParseError: { … } LoadError: { … } }`** tells them apart. Each entry names a type, and `e` has that type inside it. Look at its value there with an ordinary nested `case`. Every type needs an entry, or the `case` an `else` (`sema.caseNotExhaustive`). It works as a statement and as an expression.
  - **That's the only use of `e` while it can be several types**: reading it any other way, `fail e` included, is `sema.errorTypes`. An entry naming two types (`ParseError, LoadError: { … }`) and the `else` leave it that way.
  - **Related types join, in any order:** classes to their nearest common superclass, a narrower number to a wider one (`int32` and `int64` reach the section as `int64`, from sends as well as `fail`). An entry can name a subclass of the joined class (P25-02): `TimeoutError: { … } NetworkError: { … }`, by the rules of [`case` over classes](#case-over-classes-p25-02-2026-12-26), also next to entries for other types.
  - **Entries that name types also work when only one type can reach the section.** Naming one that can't is `sema.neverFailsWith`. A label that isn't a type is `sema.caseLabelNotType` (with one possible type, a `case` of ordinary labels stays an ordinary `case`).
  - **`[v]` in an entry with one label** binds the error, with the type the entry names. With several labels it's `sema.invalidCaseBinding`.
  - **`defer ifFailed { [e] … }`** in such a body sees the same error, with the same rules.
  - Only a caught error has these entries: not `ifFailed { [e] … }`, whose error always has one type, and not `case` in general. An error that's an object can always be told apart by class.
- **Entry points can't fail** (`sema.entryCantFail`): `main`, interrupt handlers, `@[extern: "C"]` exports, Platform hooks, `@[deferred]` messages, `init`, `destroy`. They handle failures in their section instead.
- **`@[async]` messages can fail.** The send doesn't fail: it answers a `Task of: R fails: E` that keeps the failure, and the task's waits fail with it (see "Failing tasks" under `Task of: T`). `ifFailed { }` on the send itself is `sema.cannotFail`.
- **Foreign exceptions aren't failures.** Nothing in bob unwinds: there are no landing pads or personality routines, so a C++ exception, a Windows SEH exception or a `longjmp` that passes up through bob frames skips them, and their releases, `@[mutex]` unlocks and shareable turns don't run. As with C, a library must catch its own exceptions before returning to bob code (COM already returns HRESULTs). Catching them at the C-to-bob edge and turning them into a trap is possible later.
- **Overrides are inferred.** An override may fail where the message it overrides doesn't, and the other way round.
  - **A send** must handle what any implementation it can reach fails with. A send to a leaf class's own non-failing message needs no handler, even when an override elsewhere in the family fails. A vtable send through a base class joins the failures of every override below that class.
  - **One type per family.** A message, its overrides and the protocol messages it implements fail with one type, or not at all. Classes join to their nearest common superclass. Anything else is `sema.overrideFailure`.
  - **An override of a public field's accessor can't fail** (`sema.overrideMismatch`): code that reads the field expects no failure.
- **Protocol messages declare it:** `@[fails: SinkError] msg take: …`. Their implementations may live in modules that don't exist yet, so it's written, not inferred.
  - A protocol message without the attribute can't fail. An implementation that fails is then `sema.protocolFailure`, which suggests the attribute.
  - Implementations, protocol defaults and refining protocols fail with the declared type, a subclass of a declared class, or not at all (`sema.protocolFailure`).
  - A send through a protocol type handles the declared type.
  - `@[fails: T]` names the type, qualified across modules (`@[fails: errkit.Bad]`). 
- **Any other message may declare it** (P20-02): `@[fails: LoadError] msg read: …`. It's optional, a promise to callers that the compiler checks (`MessageInfo::declaresFailure`). Without it the failure is inferred as before.
  - The body and every override below it fail with that type, a subclass of a declared class, or not at all. Anything else is `sema.declaredFailure`, as is a contract the message inherits whose guard fails with another type.
  - Callers must handle it even if nothing in the body fails yet, so a message can start failing later without breaking them.
  - It's known before any body is checked, so messages that call each other need no particular order (`sema.failureCycle` suggests it).
  - Entry points can't declare it (`sema.entryCantFail`; `init` and `destroy` take no such attribute at all). On an `@[async]` message it's the task's error type.
- **Interfaces** write each message's failure as `@[fails: T]`. For an instance message it's what a send through that class must handle, so overrides below the class count, including those of the module's private subclasses. When the calling convention differs (a non-failing override in a failing family) they add `@[abiFails: T]`, which only the compiler writes (`sema.invalidAttribute` in source). The failure types must be in the interface section (`sema.privateInInterface`) or built in. Built-in types (`ContractFailure`, `ContractPart`, `IoError`, `FileMode`, `File`, `TraceStep`, `TraceKind`, `InterruptFrame`) belong to no module: interfaces write them bare, wherever they appear, and each importer makes its own on first mention, so `@[fails: ContractFailure]` works across modules. Since interfaces are fingerprinted, a message that starts failing tells dependents to recompile.
- **The calling convention is the family's.** `MessageInfo::slotFailureType` is set on every member of a family that fails, including members that don't fail themselves, which ignore the slot. `@[deferred]` messages can't be members of such a family (`sema.entryCantFail`); an `@[async]` one passes the slot in its task.
- **Recursion.** A message's failure is known once its first `fail` has been checked. A send in a cycle that runs before that is `sema.failureCycle`.
- **Traps aren't failures.** Overflow, bounds and the other runtime checks stay fatal (design §5.6 item 4, decision 5).
- **Built-in failing sends:** `File`'s operations fail with `IoError` (see "Console, File and Clock").

**Code generation.** A message whose family fails (`slotFailureType`) takes a hidden last parameter, a pointer to the caller's slot `{ i1 failed, E error }`. Nothing unwinds. A send that can't fail (a non-failing member, called directly) still passes a slot but doesn't test it.
- **The caller** clears `failed` before the call and tests it after.
  - On failure it moves the error into the handler's parameter (or releases an unused object error) and runs the handler inline, its value joining the result in a phi.
  - With several types in the section, the error is first stored in a hidden payload enum with a member for each type (`EnumInfo::isErrorUnion`, `SemanticModel::errorUnions`), so `case` tests its tag and the enum's glue releases it. It never leaves the function and costs no allocation.
  - Or it does what `return` does (the scopes it leaves, with their defers, and the pending temporaries), stores the error in the section's local and branches to the section, which is emitted after the body in the same function.
- **`fail` that leaves** stores the error (+1 for objects), sets `failed`, and returns a zero result through the normal exit, which releases the locals.
- **`perform:`** of a failing message passes a slot of its own and traps (`unhandledFailure`, "a message sent through perform: failed"), since reflection has no caller to give the failure to.
- **The model:**
  - `MessageInfo::failureType` (null when the message can't fail), `failureSite`, `failureFixed` (declared: protocol messages, imported ones), `slotFailureType`, `errorSection`, `sectionErrors`, `sectionErrorType` and `errorLocal`;
  - `SemanticModel::failures`: one `Failure` per failing send or `fail`, with its error type, its `ifFailed { }` handler and bound local, and whether it goes to the section;
  - `SendKind::failureHandler` for the outer node of `send ifFailed { … }`;
  - in Python, `Message.failure`.

### `defer` (phase 18, design §5.6 item 4.6)
```bob
base := self pages: count;
defer ifFailed { [e] self free: base; }      # only when the scope is left by a failure
file := self open: path;
defer { file close; }                        # every exit, in reverse
```
- **`defer { … }`** runs when its scope (see "Scope exit") is left by any route. **`defer ifFailed { … }`** runs only on a failure exit: a `fail` that leaves the message, or a failure going to the `error` section (a failing send nothing handles at the send, or a `fail` in the body). An `ifFailed { }` handler that returns is an ordinary return.
- **Order:** the defers reached in a scope run in reverse, before its variables are released. They read variables as they are at the exit, not when the `defer` ran, so what's known about a local ends if something assigns it later in the scope (see "Flow narrowing"). A body's defers run before its `error` section. A defer in a loop body runs at the end of every pass.
- **`[e]`** in `defer ifFailed` is the error leaving the scope, read-only: the body's failure type (`sectionErrorType`) in a message with an `error` section, otherwise (and in the section) the message's. It's typed once the message's failure types are known, after the body or the section is checked. Where nothing can fail, a `defer ifFailed` is the warning `sema.deferNeverFails`, as it is in a block that runs as its own function.
- **The body can't leave** (`sema.deferLeaves`): no `return`, `fail`, or `break`/`continue` out of it (loops inside it are fine). A failing send in it must have `ifFailed { }` (`sema.unhandledFailure`). In a `pre`/`post` it's `sema.contractChanges`. Otherwise it's checked like the code around it, `@[noalloc]` included.
- **Code generation:** the code keeps a stack of open scopes, each with the defers reached in it. Each exit emits, for every scope it leaves (innermost first), its defers, the releases of its variables and the destroys of its stack objects, and between scopes the `Tasks run:` waits and lock releases. A failure exit passes its owned error to `defer ifFailed`, which binds `[e]` with its own reference. A defer's body is emitted once per exit.

### Error-return traces (design §5.6 item 4, decision 1)
A trace records, while the program runs, where a failure started and the places it passed through on the way to the handler that has it now. A handler can print it or read it:
```bob
v := parser term: 0 ifFailed { [e]
    Console writeTrace;          # to stderr, allocates nothing
    -1
};
steps := Console trace;          # array of: TraceStep, oldest first
```
```text
bob: error trace, oldest first:
  traces.bob:9:24 in 'Lexer next:': fails
  traces.bob:17:20 in 'Parser term:': caught
  traces.bob:18:21 in 'Parser term:': passes it on
  traces.bob:25:18 in 'traces main:': caught
```
- **The steps.** Each step is recorded when the program reaches it:
  - **`fails`:** a `fail` outside any handler starts a new trace. So does a `File` send that fails, its step naming the operation (`'File readText:'`).
  - **`passes it on`:** a `fail` inside an `error { }` section or an `ifFailed { }` block (`fail e`, or a converted error) continues the trace of the failure being handled.
  - **`caught`:** a failing send whose failure reaches an `ifFailed { }` block or the message's `error` section.
- **`TraceStep`** is a built-in record, made on first use like `ContractFailure`: `kind: TraceKind` (`fails`, `passesOn`, `caught`), `line`, `column: int32`, `file`, `message: string`. `message` is where the step is (`'Lexer next:'`; a program's own messages are named with the program, `'traces main:'`). `file` is the source file's name without its directory.
- **The build switch.** `--error-traces=on|off`, on by default at `-O0` and off at `-O1` and above (the user's call). When it's off nothing is recorded, `Console writeTrace` prints `bob: error traces are off in this build (compile with --error-traces=on)`, and `Console trace` answers an empty array. The setting belongs to each unit, so a module built without traces leaves its steps out of a traced program's trace.
- **Limits.** Each thread has its own trace, holding the first 32 steps; `writeTrace` says how many more were dropped. A new failure replaces the trace, so a handler that runs other failing code before reading it sees the newer one.
- **Code generation** (`recordTrace`, codegenFailures.cpp). Sema records a `TraceSite` per step in `SemanticModel::traceSites` (`noteTraceSite`). Codegen writes each as a private constant laid out as `TraceStep` (strings are immortal literals) and calls `bobTraceFail` (a `fails` step) or `bobTraceStep` with it on that path, after the failure is known, so a send that succeeds pays nothing. The runtime (`core/traces.cpp`) keeps pointers to the constants in a fixed buffer in the thread's state, the same per-thread record that names a pool worker's pool. `Console trace` copies the steps into a new array.

## Contracts (design §5.6 item 3)
```bob
msg push: (v: int32) -> int32 {
    pre { before := items count; check that: v >= 0; }
    items add: v;
    return items count asInt32;
    post { [result] check that: items count = before + 1 because: "push adds one item"; }
}
msg pop -> int32 {
    pre { check that: items isEmpty isFalse; error { fail StackError empty; } }   # a guard
    return items removeLast;
}
```
**Sections.** `pre { … }` runs at entry. `post { [result] … }` runs at every normal return (failures skip it), with `result` the value being returned. Both are ordinary code (locals, `if`, loops) around `check that: cond` or `check that: cond because: "text"`.
- `check` is a built-in receiver (a local named `check` hides it). `cond` is a `bool` (`sema.conditionNotBool`). `because:` takes a string literal (`sema.invalidCheck`). The first false check stops the section.
- Inside a guard's `error` block it's `sema.checkOutsideContract`: the block runs once a check is already false.
- A bare `bool` statement is `sema.bareCondition`, so a forgotten `check` can't silently do nothing.
- **Plain sections must not change anything**, since they can be compiled out:
  - changing anything but a local is `sema.contractChanges`. That covers assigning a field or a setter (`x n := 3`), changing a container, `incr`, `@[atomic]` updates, changing the value in a `@[mutex]` field's `use:`, and writing through a pointer, slice or port;
  - `fail` is `sema.failInContract`;
  - `return` is `sema.returnInContract`.
  
  Locals are fine, their fields and elements too: `ys := xs; ys add: 3;` changes a copy. A message that changes its object inside (`log append: x`) isn't checked yet.
- **pre's locals** are visible in `post`, and only there: the body and the `error` section can't see them (`sema.undeclared`). This replaces `old`. `post` doesn't see the body's locals either.
- `[result]` on a message without a result is `sema.postResult`. `[result: T]` must name the result type (`sema.typeMismatch`).
- Failing sends inside a section never go to the message's `error` section. They need `ifFailed { }`.

**A failed plain check traps**, with this report, and exits 101 (hosted):
```text
bob: precondition failed in 'Robot move:': steps <= remaining (robot.bob:10:17)
```
- The text is the condition's source, or the `because:` text. The location is the `check`.
- The runtime function is `bobContractFailed(part, message, text, file, line, column)`, and the trap reason is `contractFailed`.

**Checks in ordinary code** (assertions, P12-13, 2026-11-29): `check that: cond [because: "text"]` works in any message body, block or `error` section, not only in `pre`/`post`.
```bob
msg pop -> int32 {
    check that: items count > 0 because: "pop needs an item";
    return items removeLast;
}
```
- True carries on. False traps like a plain contract check, with the part named `check`, and exits 101:
  ```text
  bob: check failed in 'Stack pop': pop needs an item (stack.bob:3:5)
  ```
  The part is `abi::ContractPart::body` (2). The built-in `ContractPart` enum keeps only `pre` and `post`, since a body check has no guard.
- **It's a trap, not a failure:** `ifFailed { }` doesn't catch it, and the message doesn't fail. A false check is a bug.
- **The same switches as plain contracts:** `@[contracts: off]` on the message, its class or the unit, and `--contracts=off`, remove it, and a removed check isn't evaluated. So **a condition must not have side effects**: `check that: s pop = 2` would skip the `pop` when checks are off.
- In compile-time code a false check is a compile error (`compiletime.failed`, with the same report).
- `ContractCheck::inBody` marks these in the model.

**A guard:** an `error { [e] … }` block inside a `pre` or `post`. A false check runs the block instead of trapping. The block must `fail` or `return` on every path (`sema.guardMustLeave`).
- Its `fail` leaves the message directly, not through the body's `error` section. It makes the message fail (inferred, as for any `fail`).
- Its `return` answers a stand-in result, and no `post` runs for it.
- `e` is optional (`[e: ContractFailure]` if its type is written; another type is `sema.typeMismatch`). It's a `ContractFailure` record: `part` (`ContractPart pre` or `post`), `text`, `line` and `column`, all compile-time constants, so nothing is allocated until a check fails. The two types are built in and made on first use, including first use as a name in an expression (`ContractPart pre`).
- **Guards are always checked.**

**Turning plain contracts off:**
- **`@[contracts: off]`** (or `on`) on the unit, a class or a message. The innermost setting wins. Other values are `sema.invalidAttribute`.
- **`bobc --contracts=off`** removes every plain check in the unit. It never turns on what the source turned off.
- A removed check isn't evaluated. When `post` is compiled but a plain `pre` isn't (a guard post), pre's statements still run for their locals, with its checks removed.

**Protocols and overrides** (design §5.6 item 3, decision 6):
```bob
@[protocol] class Meter {
    msg level -> int32 { post { [r] check that: r >= 0; } }          # still a requirement
    @[fails: MeterError] msg take: (n: int32) -> int32 {
        pre { check that: n > 0; error { fail MeterError badAmount; } }
    }
}
class Gauge implements Meter {
    msg level -> int32 { return value; }                              # Meter's post runs here
    msg take: (n: int32) -> int32 { … post { [r] check that: r < 1000; } }   # and may add a post
}
```
- **A protocol message whose body holds only `pre`/`post` sections** is still a requirement (`MessageInfo::contractOnly`, `isRequired`), not a default: a class that conforms must implement it. A protocol default (a real body) may have a contract too.
- **Inherited contracts.** A class's instance message runs the contracts of the protocol messages it implements and of the messages it overrides, all the way up (`MessageInfo::inheritedContracts`: protocols first, then base classes from the root down). They're checked inside the message itself, so a direct send checks them as well as a send through the protocol or base class.
- **Each contract is checked once, where it's written** (`self` is the protocol, or the base class). Its plain checks are on or off by that message's own `@[contracts:]` setting and the unit's `--contracts=off`. The trap report names the message the contract is written on (`'Meter level'`).
- **A `pre` on an implementation or override** is `sema.preOnOverride`: it would demand more than the message it stands in for. An added `post` is allowed and runs along with the inherited ones.
- **A guard in a protocol's contract** fails with the protocol message's declared `@[fails: T]` (`sema.protocolFailure` otherwise). An implementation or override that inherits a failing guard fails with that type too (`MessageInfo::contractFails`), so a direct send to it must handle the failure.
- **Code generation.** The inherited contract's `self`, parameters and `[result]` share this function's slots. Its `pre` locals get slots of their own. Inherited `pre`s run before the message's own, and its own `post` runs before the inherited ones. A guard's `return` answers the stand-in result and skips the remaining posts.
- **On a `@[shareable]` class** (design §10.4 decision 6). The implementation already holds the object's turn when it checks an inherited contract. The contract's sends to `self` go through the protocol (or the protocol's module), which takes the turn, so they would trap as re-entry. Instead, the message marks its turn around each inherited contract (`bobTurnContract`, +1 before and -1 after, also on a guard's early `return` or `fail`). While it's marked, a send back into the object from the owning thread runs nested (`BobTurn::contractDepth`, `nested`) instead of trapping. It's safe because a contract only reads, and pre and post run between the message's steps. Outside a contract, re-entry still traps.
- **Across modules** (`codegenContracts.cpp`). An implementation in another module doesn't compile the protocol's contract itself. It calls functions that the protocol's own module compiled, so the check text, the trap's file and line, and the `@[contracts:]` / `--contracts=off` setting all stay with the unit that wrote the contract.
  - **Which messages:** protocol messages, `@[open]` messages, and the messages an open one overrides (`MessageInfo::contractElsewhere`). Any other message is only overridden in the unit that declares it.
  - **The functions.** For every such exported message with a `pre` or `post`, its module defines:
    - `<symbol>.pre`: `i32 (self, params…, frame, failure, resultOut)`;
    - `<symbol>.post`: `i32 (self, params…, frame, [result,] failure, resultOut)`;
    - `<symbol>.drop`: `void (frame)`, only when the frame isn't empty.

    They exist whether or not the contract is switched on: switched off, they just answer "proceed", so the interface doesn't change with the setting.
  - **The status** each pre/post function answers:
    - `0`: proceed;
    - `1`: a guard returned. Its stand-in result, owned, is in `*resultOut`, and the implementation returns it without running any post.
    - `2`: a guard failed. The protocol's failure slot `{ i1, E }` holds the error, and the implementation copies it into its own slot and returns.
  - **The frame.** pre's locals (`MessageInfo::frameLocals`, laid out by sema in `frameOffsets`, each slot at least a word so a closure's box pointer fits) live in a byte buffer of `frameSize` bytes that the implementation allocates in its own stack frame. It zeroes the buffer at entry, passes it to pre and post, and calls `drop` on every return. A heap object made in pre for one of these locals isn't placed on the stack: it would outlive pre.
  - **The interface** writes `@[contract: "pre post fails", contractFrame: "<size> <align>"]` on the message. `fails` means a guard can fail; `contractFrame` is left out when pre declares nothing. The importer reads these into `exportedPre`, `exportedPost`, `contractFails` and `frameSize`/`frameAlign`; the contract's source isn't in the `.bobi`.

**Code generation.**
- pre's statements come first in the function.
- A normal return stores the result in a slot, does what `return` does for temporaries and groups, and branches to one post block. The post block binds `result`, runs the checks, then releases the locals and returns.
- A false check branches to the guard's block, or to `bobContractFailed`.
- **The model:** `SendKind::contractCheck` and `SemanticModel::contractChecks` (per `check`: part, text, message, file, line, column, `enabled`, the guard and its `e`); `MessageInfo::pre`, `post`, `preActive`, `postActive` and `resultLocal`; `AnalyzeOptions::contractsOff` and `source` (the driver and the query API pass the source, for the report).

## Overflow and traps
- `+ - *`, `negated`, `abs` and `shl` follow the overflow mode: `trap` (default), `wrap` or `saturate`. It's set with `@[overflow: …]` on the unit, a message, a statement group or a parenthesised expression, and the innermost wins.
- Division and remainder by zero always trap. Signed `MIN / -1` traps in `trap` mode, gives `MIN` in `wrap` and `MAX` in `saturate`. `MIN % -1` is `0` in every mode.
- A shift amount below 0 or at least the bit width always traps.
- `asX` conversions trap when the value doesn't fit (including NaN and out-of-range reals). Real→integer truncates toward zero.
- A trap calls the runtime's `bobRuntimeTrap(reason)`, which prints `bob: runtime trap: <reason>` to stderr and (hosted; freestanding: see above) **exits with code 101** (the code Rust uses for panics). Reasons: `integer overflow`, `division by zero`, `conversion out of range`, `shift amount out of range`, `value out of range` (into a subrange, a slice count or a port number), `no next or previous member` (`succ`/`pred`), `index out of range`, `invalid pointer (null or misaligned)` (`asPointer`), `a 'do:' ran a for loop's body after the loop stopped` (`for … in` over a class's `do:`, see Statements), `a string doesn't fit the buffer it's written into` (`utf16Into:`), and `stack overflow` (Linux and macOS, see Containers, "Stack overflow"). bob.md, Appendix B, lists them all.

### Proven ranges (P12-24)
A check that can't fail is left out. `sema::integerRange(node, model)` (`src/semantic/ranges.h`, no LLVM) gives the values an integer expression can have, and code generation consults it. What it knows:
- an integer literal, and a literal constant (`@[constant] LAST := 3`), is that one value;
- a value of an integer subrange type is within the subrange's bounds. Every write to one is checked, so this holds everywhere, as it already does for a fixed array's unchecked `at:`. Writing raw bytes through a pointer or a union can break it, as it can there;
- a `for x in a to: b` variable is between the least `a` can be and the most `b` can be. It's read-only, and the bounds are evaluated once, before the first pass;
- `a + b`, `a - b`, `a * b` combine their operands' ranges. A checked one is at most its type's range, since it traps instead of giving a value past it; a wrapping or saturating one that could pass it can be anything of its type;
- anything else has its type's range. Nothing is learned from conditions, and the range of a mutable non-subrange variable is its type's.

Where it's used:
- **Conversion into an integer subrange** (an assignment, an initial value, an argument): no `value out of range` check when the value's range is inside the bounds (`Generator::convertValue`).
- **Checked `+ - *`:** no `integer overflow` test when the result's range fits the operand type (`sema::cannotOverflow`). This also opens the way for LLVM: in `k := k + 1` on a `k: 0 to: 10` inside loops with constant bounds, once the addition can't overflow, LLVM counts the loops' passes and removes the remaining range check itself (nbody: the SIMD version went from 215 to 201 ms).
- **A vector's `at:`:** no lane check when the index's range is inside the lanes.

`EndToEnd.ProvenRangesDropChecks` (`tests/programs/provenRanges.bob`) checks what's dropped and what's kept at -O0. `run/trapSubrangeCounter.bob` checks that an increment past a subrange still traps. Not yet: division and remainder (a divisor that can't be 0 or -1), dynamic array indexes, and ranges learned from `if` conditions. Dropping the zeroing of locals written before they're read isn't done in bob. LLVM already drops it for scalars, and for arrays whose writes it can see (in nbody, once the checks are gone). What's left there measured as nothing.

### Constant expressions that must trap (P33-02)
`sema.alwaysTraps` is an error for an expression whose constants say it can only trap:
```text
x := n / 0;                    # this divides by zero, so it always traps
x := 1 shl 40;                 # 'int32' has 32 bits, and this shifts it by 40
x: int32 := BIG + BIG;         # this is 4000000000, which doesn't fit in 'int32'
x := 300 asUInt8;              # this is 300, which doesn't fit in 'uint8'
c := Color blue succ;          # 'blue' is the last member of 'Color'
q: Percent := 100 + 1;         # this is 101, which isn't in 'Percent'
x := row at: 2 + 2;            # on a fixed array of 4; also a negative index on an array, a slice or a string's bytes
```
- **What it works out:** literals, constants (`@[constant]`) and `+ - * / %`, `shl`, `shr`, `and`, `or`, `xor`, `negated`, `abs`, comparisons, `asX`, `succ`, `pred` and `if` expressions of them, in the overflow mode that applies. One constant operand is enough where it settles the matter, as in `n / 0`. Vector lanes, port numbers and bit-fields are checked too.
- Constants made from other constants are followed 512 operations deep; past that the value counts as not worked out.
- **Not variables**, whatever they were given: `zero := 0; x := n / zero;` traps when it runs.
- **Code that a constant rules out isn't looked at**, so `if SHARDS > 0 { x := n / SHARDS; }` is fine when `SHARDS` is 0. That goes for the arms of `if`, the right side of `and` and `or`, loops that run no times, and what follows `if SHARDS = 0 { return 0; }`. When the condition has a constant whose value isn't worked out here (`T meta size`, a constant that runs code), neither arm is looked at, nor any arm of a `case` over a constant.
- A generic block is looked at once, where it's written. A value blank isn't a constant there, so `n / size` is never reported, whatever fills in `size`.
- Compile-time code is checked too, so `@[constant] BAD := 10 / 0;` is this error. A trap that isn't found this way is `compiletime.failed` as before.
- The check runs only when the unit has no other errors.

## `@[noalloc]` (phase 16, proposals.md §1)
```bob
@[noalloc] type ByteHandler := block { uint8 };
class Ring {
    private { data: array of: int32 by: [0 to: 15]; head: int32; }
    public { count: int32; }
    @[noalloc] msg add: (v: int32) { data at: head put: v; head := if head = 15 { 0 } else { head + 1 }; count := count + 1; }
    @[noalloc] msg each: (f: block { int32 }) { 0 to: count - 1 do: { [i] f run: (data at: i); }; }
}
```
**The promise.** Running a `@[noalloc]` message, and everything it calls, never calls the allocator to allocate or free and does no retain or release on a heap object. The compiler proves it; when it can't, the error names the path from the message to the first thing that may allocate, as in `'Uart handle:' is @[noalloc] but may allocate: handle: → store: changes the size of a container, which may reallocate it`.

**Where it comes from** (`MessageInfo::noalloc`)
- `@[noalloc]` on the message, else on its class, else on the unit header (`@[noalloc] module drivers, 1.0.0`). `@[allocates]` on a message or class opts out of the default around it. Both on one message is `sema.invalidAttribute`, and so is a value or `@[noalloc]` on a `@[compiletime]` message.
- **Required:** an override of a `@[noalloc]` message, and a class's implementation of a `@[noalloc]` protocol message, are `@[noalloc]` too, whatever they say. `@[allocates]` there is `sema.overrideMismatch`. So is inheriting a non-`@[noalloc]` implementation from another module.
- **Implied:** interrupt handlers and Platform hooks (§ Interrupt handlers, § Freestanding programs).
- **Trusted:** an imported message declared `@[noalloc]` in its interface, and a C import declared `@[extern: "C", noalloc]`. Those aren't checked here.
- Interfaces write the declared (or required) attribute, never the inferred effect, which would change the fingerprint with every edit.

**The effect analysis** (`analyzerEffects.cpp`) runs after escape analysis, once the unit has no other errors.
- Every message with a body gets a summary: the first thing in it that may allocate (`MessageInfo::mayAllocate`, `allocationReason` as `a → b what`), the messages it calls, and the block parameters it runs (`runsBlockParam`). Effects spread from callee to caller until nothing changes, so recursion is fine.
- Only a declared or required `@[noalloc]` is an error. Everything else is inferred and reported by `bobc --explain-effects`. When the path runs through another `@[noalloc]` message, only that message reports it.

**What allocates or touches a reference count.** The codes are `sema.noalloc.allocates`, `sema.noalloc.heapObject` and `sema.noalloc.unknownTarget`.
- **Objects:** creating one on the heap (`heapObject`; the escape analysis decides, see § Classes, and `--explain-dispatch` says why), `copy`, `new` through reflection. A stack object is fine unless its class (or a superclass) has a reference field, which is released when the object is destroyed. Its field initializers and `init` are checked as calls.
- **Strings and containers:** concatenation, `printString`, `split:`/`join:`, the UTF-8/UTF-16/C conversions that make a string, string interpolation, array and set literals, `keys`/`values`, `toUtf8`; `add:`, `remove`, `removeLast`; `at:put:` on a dynamic container (it may copy or grow); walking a dictionary, hashtable or set. Any other built-in send whose result is a new reference (`makes a new '…'`). Fixed arrays, `at:`, `first`/`last`, `count` and the string views are fine.
- **Stores of references:** assigning a reference field (directly, or through a generated setter) or a fixed-array or slice element of reference type, and assigning a reference-holding local again after its declaration. Releasing the old value may free it.
- **Owned results:** a message send whose result is a reference (`sends 'x', which answers a reference that this code then owns`), or that can fail with one; returning or failing with a reference (a string literal or constant is fine); a non-inlined block that answers one.
- **Weak reads:** reading a `@[weak]` or `@[unowned]` variable or field retains what it finds. (An `@[atomic]` field holds plain data only, so reading one is fine.)
- **Closures:** a non-inlined block that becomes a heap closure (`heapObject`, with the escape reason). A stack block is fine; its body is checked as part of the message.
- **Unknown code** (`unknownTarget`): a C import or an imported message not declared `@[noalloc]`; a protocol send whose protocol message isn't `@[noalloc]` (implementations in other modules can't be seen); a send of an `@[open]` message that isn't `@[noalloc]` (another module's override may allocate); a contract inherited from another module's message that isn't `@[noalloc]`; an executor's messages, except `assume:`; calling a block of unknown origin; a C function pointer; `perform:`, `get:of:`, `set:of:to:`, `Class named:`; `Interrupts runDeferred`.
- **Also:** `@[async]` sends and task operations (durations are fine), `Semaphore count:`, a constant built where it's used (an array, say).
- **Fine:** arithmetic, comparisons, records, enums, bit sets, inlined blocks and loops, pointers, slices, ports, `Cpu`, `@[atomic]` plain data, locks, deferred sends, and calls of messages whose own effect is clean (through a vtable: every implementation in the unit).

**Blocks** (decision D2, proposals.md §1.9)
- **Block parameters are pass-through.** Running a block parameter (`f run: x`) doesn't make a message allocate. Passing its own block parameter on to another message that runs it is the same. The caller then checks what it passes: a literal (whose body is part of the caller's check), a `@[noalloc]` block, or a variable only ever set to those is fine. Anything else is `passes a block that may allocate to 'each:', which runs it`, but only where the call has to be noalloc. Ordinary code may hand `each:` a block that allocates, and the call then allocates.
- **`@[noalloc]` block types**, named (`@[noalloc] type ByteHandler := block { uint8 };`) or inline (`f: @[noalloc] block { uint8 }`, `h: @[noalloc] block { int32 } := …`). `@[noalloc]` on any other type is `sema.invalidAttribute`, and so is any other attribute on a block type, or any attribute on a `cFunction` type.
  - A `@[noalloc]` block converts to the plain shape, never the reverse (`sema.typeMismatch`). A literal takes the type it's given, and then its body is checked on its own: `this block is @[noalloc] but may allocate: makes a string`. Inside it, a parameter of the enclosing message isn't known (the block may outlive the call), and reading a reference variable that the enclosing code assigns again is an allocation.
  - Calling a `@[noalloc]` block is fine anywhere. That's how a stored callback, such as a driver's byte handler, is reached from noalloc code.
- Every other block call in noalloc code is `unknownTarget`: a plain block field, a local of plain block type that isn't known, a block a message returns.

**Borrowed functions.** A message whose effect is clean and that runs none of its block parameters (declared `@[noalloc]` or not) can't drop a reference while it runs. Its non-inlined blocks are the same. So the generator holds every reference in it at +0 and emits no retain or release there (`SemanticModel::borrowedMessages`/`borrowedBlocks`; `--explain-effects` says `borrows its references`). A message that runs a block parameter keeps its retains, because ordinary code may give it a block that drops what it reads. Those retains never free anything in noalloc code, since nothing can be dropped there.

**Not done:** borrowed returns (`@[borrowed] msg current -> Part`), borrowed weak reads, non-atomic reference counts for early boot, and a build that traps when trusted code allocates after all (proposals.md §1.9).

## Other errors
Codes for mistakes that need no rule of their own beyond the message. The rest are next to their feature above.

| Code | When |
|---|---|
| **Units** | |
| `sema.noMain` | a program has no `main:` |
| `sema.importSelf` | a unit imports itself |
| `sema.badInterface` | a `.bobi` file can't be read as the interface of its module; recompile the module |
| `sema.nestedSection` | an `interface { }` or `implementation { }` inside another section |
| **Classes** | |
| `sema.recursiveClass` | a class inherits from itself |
| `sema.invalidSuper` | `super` as anything but the receiver of a send, or in a class with no superclass |
| `sema.notAProtocol` | `implements` with something that isn't a `@[protocol]` class, or `implements` on a protocol, which refines another with `inherits` |
| `sema.protocolField` | a protocol with fields |
| **Types** | |
| `sema.recursiveType` | a named type defined in terms of itself |
| `sema.emptyEnum` | an enum without members |
| `sema.enumValueNotConstant` | a member's value that isn't an integer literal |
| `sema.invalidEnumStorage` | an enum stored as something other than an integer type |
| `sema.invalidStorage` | a storage type on a named type that isn't a subrange of numbers |
| `sema.invalidSubrange` | bounds of two different types, or not whole numbers or enum members |
| `sema.invalidIndexType` | a fixed array indexed by something other than an enum or a subrange |
| `sema.fixedArrayTooLarge` | a fixed array of more than 1,048,576 elements |
| **Statements and expressions** | |
| `sema.assignToType` | `Name := …` where `Name` is a type |
| `sema.jumpOutsideLoop` | `break` or `continue` outside a loop |
| `sema.caseLabelOutOfRange` | a `case` label that the subject's type can't have |
| `sema.emptyCaseRange` | a label such as `(9 to: 1)` |
| `sema.invalidInterval` | `for` or `to:do:` bounds that aren't integers or, for `for`, enum members |
| `sema.notARecord` | `.field` on something without fields, or through a pointer to it |
| `sema.unsignedNegate` | `negated` on an unsigned number |
| `sema.notAStatement`, `sema.notAnExpression` | something in a place where it can't be |
| **Threads** | |
| `sema.invalidExecutor` | an executor declared with more than its name: it's `@[executor] ui;` |
| `sema.unknownExecutor` | `@[runsOn:]` with a name that is no executor |

`compiler warning:` and `compiler note:` in compile-time code are reported as `compiletime.warning` and `compiletime.note`.

## For tools
`sema::SemanticModel` keeps every result keyed by AST node id:
- `expressionTypes`: the type of every expression;
- `localRefs`: the variable behind an identifier, declaration, implicit-declaring assignment or `for`;
- `sends`: how each send is implemented (kind, operand type, target message or record, overflow mode, and in `core` the core's declaration when it's one of those);
- `fieldRefs`, `caseRanges`, `implicitDeclarations`, `exhaustiveCases` (a `case` that covers every value);
- `enums` and `namedTypes`. A `for` over a collection records its `collectionRange` send on the `for` statement, because the iterable may itself be a send (`s bytes`).

Containers declared bare (`b: array;`) start as *pending* types. Once the element type is inferred, `Type::resolved` points to the final type. `typeOf()` and `sema::canonical()` always return the final type.

`analyze()` always completes and leaves a partial model even when there are errors. The library has no LLVM dependency.
