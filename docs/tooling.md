# Writing tools against bob's libraries
Three libraries without LLVM, each built on the one before:

| Library | What it's for |
|---|---|
| `bob::syntax` (`src/syntax`) | lexer, parser, syntax tree, lint: formatters, highlighters, anything that needs no types |
| `bob::semantic` (`src/semantic`) | names, types and sends on top of the tree: linters, documentation generators, refactoring |
| `bob::tooling` (`src/tooling`) | the documents an editor has open and what the front end says about them: problems, outline, classes, semantic tokens, definition, hover, completion, references, rename |

An editor or IDE wants [`bob::tooling`](#editors-and-ides-bobtooling). `bobc --serve` ([serve.md](serve.md)) is the same
thing as a process that speaks JSON. The rest of this page is about the two libraries below it.

# Editors and IDEs: bobTooling
## Linking it
```cmake
set(BOB_TOOLING_ONLY ON)
add_subdirectory("D:/code/bob" bob EXCLUDE_FROM_ALL)
target_link_libraries(mytool PRIVATE bob::tooling)
```
No LLVM is needed and nothing is downloaded ([building.md](building.md#only-the-tooling-libraries)). The public headers are
C++17 and all in `bob/tooling/`; bob's own folders and compiler options don't reach the tool.

| Header | What |
|---|---|
| `workspace.h` | `Workspace` |
| `types.h` | the answers: plain structs of strings, numbers and vectors |
| `version.h` | `kApiVersion`, `bobVersion()`, `frontEndId()` |
| `internalError.h` | `InternalError` and `BOB_INVARIANT` |

```cpp
#include "bob/tooling/workspace.h"

bob::tooling::Workspace workspace;
bob::tooling::Options options;
options.modulePaths = {"D:/project/lib"};       // where imported modules' .bobi are, as for --module-path
workspace.setDefaults(options);

workspace.open("D:/project/app.bob", text, 1);
for (const bob::tooling::Problem& problem : workspace.diagnostics("D:/project/app.bob")) {
    // problem.severity, problem.range, problem.message, problem.fixes
}
for (const std::string& other : workspace.change("D:/project/shapes.bob", newText, 2)) {
    // `other` imports shapes: its answers may differ now, so ask for its diagnostics again
}
```
What each question answers is described in [serve.md](serve.md#methods), which has the same ones.
[References](#references-and-the-symbols-behind-them), [rename](#rename) and [semantic tokens](#semantic-tokens) are described below.

## The contract
- **Text and paths** are UTF-8, in and out. Lines and columns are 1-based and columns count code points; offsets are UTF-8
  bytes. Ranges are end-exclusive. Two paths are the same document whatever the case of their ASCII letters or their
  slashes (`Workspace::keyOf`).
- **Order doesn't matter.** The same open documents give the same answers, in whatever order they were opened, changed or
  asked about. One answer also depends on a document's own earlier texts: `semanticTokens` while it has a syntax error.
- **Analysis is lazy.** `open` and `change` analyze nothing; the first question does, for that document and the open
  modules it imports. An open module is imported as its text is now, not as its last built `.bobi`.
- **Threads.** One thread at a time uses a `Workspace`; several threads can each have their own. The libraries have no
  mutable global state.
- **Stack: at least 8 MB, on the thread that calls.** Windows gives a thread 1 MB unless told otherwise, and deeply nested
  source overflows that, which ends the process. With 8 MB no source does, in Debug or Release: nesting and declarations
  that need each other have limits (`parse.tooDeep`, `sema.tooDeep`, `sema.typeTooLarge`). Pass the size to
  `_beginthreadex` with `STACK_SIZE_PARAM_IS_A_RESERVATION`, or link with `/STACK:8388608`; `std::thread` can't be given
  one and uses the program's. On Linux and macOS, give the thread its size with `pthread_attr_setstacksize`.
- **Bad source gives problems, never an exception.** A path that isn't open is `std::out_of_range`. A bug in bob that it
  notices is `bob::tooling::InternalError`, with the file and line; out of memory is `std::bad_alloc`. The workspace is
  usable after any of them, and the document concerned is analyzed anew after its next change.
- **Nothing ends the process.** The three libraries never call `abort`, `exit` or `assert`, and write nothing to stdout or
  stderr. A check uses `BOB_INVARIANT(condition, "what")`, which throws `InternalError`. An access violation or an endless
  loop would still be fatal; [fuzzing](building.md#fuzzing) looks for those.
- **Files.** It reads the `.bobi` files of modules that aren't open and, for `definition`, their sources. It writes none.
- **Platforms.** `Options` has nothing like `--target=`. A document is read for the system of the platform folder it's in
  (`platform/linux/…`), else for the one the tool runs on. That decides what `Target` answers, which sides of the
  conditions it decides are used, and which platform folders imports are looked for in, among the open documents too
  (semantics.md, "`Target`" and "Platform folders"). What only `--target=` checks isn't reported: `sema.otherTarget`,
  `sema.notOnTarget`, and the records Linux and macOS can't take in a C signature.
- **Answers are copies** that hold no pointer into the workspace. A `session()` is immutable and stays readable after the
  document changes or closes.
- **Versions.** `kApiVersion` goes up when the public headers change incompatibly. `frontEndId()` is a hash of the
  libraries' sources; `bobc --version` prints its own on the second line. When a tool's differs from a project's `bobc`,
  the two may disagree about a program. It's a reason for a warning only: a changed comment changes the id too.

## The core
The messages of `int32` and the other scalar types are declared in bob, in a source compiled into the library
([semantics.md](semantics.md#the-core)). `definition` on `a + b` or `n min: 3` answers a place in it.
- **The path is `bob:core/scalar.bob`**, which is no file. `Workspace::builtinSource(path)` gives the text of either, and nothing for
  any other path. Show it read-only: opened as a document it has errors, since only the core itself may use
  `@[intrinsic]`.
- **`sort` and `sort:`** of arrays, fixed arrays and slices are in a second one, `bob:core/containers.bob`, and hover says `from core.containers`.
- **`hover`** gives the declaration, `from core.scalar`, and `answers Meters here` when a distinct type gets its own type
  back from its base's message.
- **`complete`** lists the core's messages, the operators `and`, `or`, `xor`, `shl` and `shr` included, but not `+` and the like.
- **`references` and `rename`** don't cover them.

## References, and the symbols behind them
```cpp
bob::tooling::References found = workspace.references(path, position, /*includeDeclaration*/ true);
for (const bob::tooling::Reference& use : found.references) {
    // use.location, use.kind, use.parts
}
// found.notSearched: modules that may have more, but aren't open as source
// found.notAnalyzed: open documents that may have more, but don't parse
```
The answer covers the open documents and is the same from the declaration and from any use. It's empty where no
declaration is named: a built-in, a keyword, a comment, the text of a string (the code in `\(…)` counts).

**A symbol** is a declaration, identified the same way in every document that uses it: its module and its path in there.
Locals, parameters (a block's too), fields, messages, types (classes, protocols, records, enums, aliases, distinct types),
enum members, constants, `@[threadLocal]` variables and executors are symbols. `self`, tuple and block labels, and the names of modules and namespaces aren't.
Each document's uses are recorded when it's analyzed (`src/tooling/uses.cpp`) and kept until it changes.

**Kinds.** `declaration`, `override` and `implements` are declarations; `includeDeclaration = false` leaves out only the
first. `read` and `write` are of variables, fields, constants and enum members; `send` is of messages, and of what a public
field generates: `p count`, `p count := v`, and `count:` in `Point count: 1`. What a send changes is written too: `xs` in
`xs add: 1`, `n` in `n incr`, `p` in `p moveBy: 1` when `moveBy:` is `@[mutating]`. `typeUse` is a written type, `import` a name
in a `use x { A, B };` list.

**Ranges.** `parts` has a range for each piece of the name, and `location.range` is the first. `at: 1 put: x` has two, with
their colons. A setter's range is `count`, without the `:=`. `for x in list` sends `do:` to an object without writing it:
that reference has `implied = true` and the range of `list`.

**Messages come in families**, which have to keep one name, and a message stands for all of its own:
- what it overrides and what overrides it;
- the protocol requirement it implements, with every other implementation, inherited ones included. A send to a protocol
  type is a use of the requirement. A protocol that refines another belongs with it;
- a public field and the accessors it generates, and custom ones that replace them;
- a getter and a setter that one send needs both of (`p position moveBy: 3`, where `moveBy:` changes its receiver);
- a public field that meets a protocol's requirement (`msg count -> int32;` and `count: int32`), with the requirement's
  family: the field is an `implements`.

These are on their own: a class-side message with other parameter or result types than the inherited one, which it replaces instead of overriding, a private field beside a message with its name, a
getter and a setter without a field that no send needs both of, and a message that `extends` adds to a type of another module or a built-in one. A
message added by `extends` to a type of the same unit is that type's own.

On `msg at: (int32)` the label is also the parameter's name; asked there, the answer is the message's. In the body it's the
parameter's.

**What isn't searched** is named, never left out silently. `notSearched` lists the modules read from a `.bobi` that declare
part of the family or are built on one that does. `notAnalyzed` lists the open documents that have a syntax error and
import such a module, or that import it without being able to see it: modules that import each other. Both are empty for
what other modules can't use.

**Constants of open modules.** Tools don't run compile-time code, so a constant's value isn't known. The interface text an
open module gives its importers has `@[constant, initialized] NAME: T;` for one that isn't a bare literal: its type without
its value. `bobc` never writes that and rejects it in a file (`sema.invalidConstant`).

**Generic blocks** ([semantics.md](semantics.md#generics-docsbob-proposal-genericsmd)). Code in one is analyzed with `T` as a type
of its own, in `SemanticModel::blockModel`, and every answer about a place in there comes from that (`codeAt`, uses.cpp).
- `Vector` is one class and `Vector>>push:` one message, wherever they're met: in the block, on a `Vector of: int32`, in
  another module. The same goes for the messages of an `extends array of: T`.
- A blank is a symbol: its declaration, `T` in the block, `requires T`, and the name in `Pair of: [K: string, V: int32]`.
- A message that a block requires is in one family with what each type that fills in the blank has for it, as a
  protocol's is: renaming `Job rank` renames the `rank` in `requires T { … }` and the sends to a `T`.
- Only declarations are found in a block that has errors that keep it from being analyzed.
- Hover says `generic class Vector [T: type]` (or `record`, `enum`), and `blank T: type` with what's required of it.
- Completion on a `T` offers what `requires` lists. Elsewhere it also offers the messages generic blocks add to the
  receiver's type, sent already or not, with the result as written (`map: -> array of: R`). It doesn't look whether the
  elements meet `requires`: a send that doesn't fit is an error that says why.

## Rename
```cpp
bob::tooling::PrepareRename name = workspace.prepareRename(path, position);   // name.target or name.refusal
bob::tooling::Rename rename = workspace.rename(path, position, "start:end:");
if (!rename.refusal) {
    for (const bob::tooling::FileEdits& file : rename.files) {
        // file.path, file.version, file.edits: sorted, apart, all counted from the text as it is
    }
}
```
`rename` gives a new name to everything `references` lists, and changes no document itself. The answer is every edit or a
refusal, never some of the edits.

**How it's checked.** The edits are applied to a private copy of the open documents, and the ones concerned are analyzed
again. Every name must then stand for the same declaration as before, and there may be no new diagnostic. So a rename never
gives texts that say something else, whatever the reason would have been. One name may hide another if no use changes its
meaning.

**A keyword message** is renamed as a whole: `at:put:` to `place:value:`. The number of keywords stays. A parameter named by
its label keeps its own name when something uses it: `msg at: (int32)` becomes `msg place: (at: int32)`. Renaming that
parameter gives it a name of its own in the same way and leaves the message alone.

**Text isn't touched:** comments and strings stay. Where the compiler reads a name from a string (`interruptEntry: "irq"`,
`perform: "area" on:`) the check above notices and the rename is refused, with the string as its location. A string put
together while the program runs can't be noticed.

| Code | Refused because | Location |
|---|---|---|
| `rename.nothing` | there's no name at the position | |
| `rename.inText` | it's in a comment or a string | the comment or string |
| `rename.keyword` | it's a reserved word | the word |
| `rename.builtIn` | nothing in bob source declares it: a built-in, a label, a module or namespace, or a name that can't be resolved; or a generic block requires it and a type that fills in the blank has it built in | the word, or the declaration |
| `rename.special` | bob gives the name its meaning: `main:`, `init`, `destroy`, `copy`, operators, a C function without `@[symbol: "..."]`; also for a new name such as `init` or `class` | the declaration |
| `rename.implicitUse` | the name is sent without being written: `do:` by a `for` over an object, or a setter that stores a changed value | what the `for` goes over, or the accessor |
| `rename.syntaxError` | a document that may use it doesn't parse | the first error |
| `rename.notAnalyzed` | an open document that may use it can't import its module: modules that import each other | the first error |
| `rename.notSource` | a module that has or may use it isn't open as source | its `.bobi` |
| `rename.invalidName` | the new name isn't one: not a word, a reserved word, a type without a capital letter, a keyword without its colon | |
| `rename.keywordCount` | the new name has more or fewer keywords | |
| `rename.collision` | the new name is taken: in the same scope, class, enum or unit, anywhere up or down the hierarchy of a class in the family, for a type also in a module that imports it, or by a variable or field that a use would then mean | the other declaration |
| `rename.changesMeaning` | something else wouldn't mean the same, or would be an error, which the message gives | the first such place |

**What it can't know.** Files that aren't open: a program that imports the module, and prebuilt modules no open document
reads. A client that knows the project opens those that import the module first. In a document with errors other than
syntax errors, a name that couldn't be resolved isn't a use of anything.

**Time.** Measured 2026-12-26 in Release with every program under `tests/programs` open (169 files, 380 KB), for the most used
message other modules can use (20 uses in 5 files):

| Request | Time |
|---|---|
| `references`, the first: analyzes every open document | 68 ms |
| of that, recording the uses of all of them | 10 ms |
| `references` again | 0.12 ms |
| `rename` | 23 ms |

## Semantic tokens
```cpp
for (const bob::tooling::SemanticToken& token : workspace.semanticTokens(path)) {
    // token.range, token.kind, token.isDeclaration, token.isReadonly, token.isMutating, token.isAbstract
}
```
What each identifier in a document is, for colouring it: in order, never overlapping, each on one line. A keyword message has
a token for each keyword, with its colon (`at:` and `put:`). They come from the uses recorded with the analysis, so a name is
what `references` says it stands for. The same walk notes the names that have no symbol: built-in messages and types, tuple
labels, modules and namespaces.

| Kind (`SemanticKind`; its name in JSON when that's different) | What |
|---|---|
| `classType` (`class`), `protocol`, `record`, `enumType` (`enum`) | types, also generic classes and built-in ones with a capital letter (`File`, `Console`, `Semaphore`) |
| `enumCase` | an enum's member |
| `alias`, `distinctType` | `@[alias] type A := …`, `type B := …`; a generic block's blank `T` is an alias of what fills it in |
| `message` | sent to an object or a value, or one of the unit's own |
| `classMessage` | `@[static]`, sent to a type |
| `field` | of a class, record or tuple, also where a message reads or sets it (`p title`, `title:` in `Page title: "a"`); a `@[threadLocal]` variable |
| `local`, `parameter`, `blockParameter` | the variable of a `for` is a `local`, the `[e]` of an `error` section a `blockParameter` |
| `constant` | also an executor, and a blank that is a value (`size: int32`) |
| `module`, `nameSpace` (`namespace`) | also a program's own name; in `kit.net.Socket` each piece is a token |

| Modifier | Where |
|---|---|
| `declaration` | an override and an implementation too |
| `readonly` | constants, `readable` fields (also in the class, which may change them), and variables that can't be assigned, such as parameters |
| `mutating` | a `@[mutating]` message, or a built-in one that changes what it's sent to (`list add: x`) |
| `abstract` | a message without a body, and a class that has one it doesn't define |

bob has nothing for deprecated declarations, so there's no such modifier.

**No token:** keywords, `self`, `super`, literals, operators, the names of attributes, and what bob spells in small letters:
`int32`, `string`, `array of:`, `check`. A name that couldn't be resolved has none either.

**With a syntax error** nothing is analyzed. The answer then comes from the document's last text that had none, for the lines
that are still the same, wherever they are now. Lines that were changed have no tokens, and there are none at all if no text
since `open` was free of syntax errors. `hasSyntaxError` tells which it is. Only the document's texts count, not whether anything was
asked in between, and names mean what they do with the other open documents as they are now. While there's such an error the
workspace keeps one more analysis of that document.

**Time.** Measured 2026-12-28 in Release with every program under `tests/programs` open (243 files, 550 KB):

| | Time |
|---|---|
| analyzing all of them | 199 ms |
| of that, recording the uses | 20 ms (17.5 ms before there were tokens) |
| `semanticTokens` of all of them, 31,059 tokens | 3.9 ms |
| of the largest (12.7 KB) with a syntax error | 0.13 ms |

## The analysis behind the answers
`Workspace::session(path)` gives the `bob::query::Session`: the syntax tree and semantic model described below. To use it,
also link `bob::semantic` and include its `query.h`. That brings `src/semantic` and `src/syntax` into the tool's include
path, with names like `types.h` and `query.h`. The Windows SDK has a `Query.h` too, and Windows ignores case, so do it in a
library or source file of its own that includes no Windows header.

## Rules for the libraries' own code
- No `assert`, `abort`, `exit` or `std::terminate` (`Tooling.FrontEndHasNothingThatEndsTheProcess` checks the sources):
  use `BOB_INVARIANT`. No `noexcept` on anything that can throw.
- Recursion over source or over declarations needs a depth limit or a list of what's in progress.
- `bobTooling` links `bobSemantic` as `PRIVATE`, and only `src/tooling/include` is public.
- The checked STL (`_MSVC_STL_HARDENING`; `_GLIBCXX_ASSERTIONS` and `_LIBCPP_HARDENING_MODE` with GCC and Clang) goes into
  the copies `bobToolingTests` and `bobFuzz` compile, never into these libraries: a failed check ends the process and
  nothing can catch it.

# bobSyntax and bobSemantic
`bobSyntax` (`src/syntax`) is the lexer, parser and AST as a standalone static library, with **no LLVM dependency**. The compiler (`bobCompiler`) is one client. Formatters, linters, syntax highlighters, documentation generators and refactoring tools are others. Link `bob::syntax` and include from `src/syntax`.

## Where the libraries sit in the compiler
```text
source → lexer → parser → syntax tree                       (bobSyntax, no LLVM)
       → analyzer: names, types, inference, dispatch,
         escape analysis, checks          ⇄ compile-time JIT   (bobSemantic, no LLVM)
       ⇒ open documents and what an editor asks                (bobTooling, no LLVM)
       → LLVM IR → LLVM optimiser → object file              (bobCompiler)
       → lld-link with bobrt.lib → .exe / .lib / .dll / .efi
         (ld.lld for Linux and ld64.lld for macOS, with libbobrt.a)
```
The analyzer decides everything: every expression's type, how each send is dispatched, where each object lives, which checks are needed. The code generator only carries out those decisions. That split is why the same model can serve the compiler, the Python bindings and other tools.

## Design rules the library keeps
- **Lossless.** `lexer::TokenStream` keeps every byte: tokens plus trivia (whitespace, newlines, line and block comments). `lexer::reconstructSource(stream, text)` reproduces the source exactly. That's what formatters and doc-comment extraction need.
- **Reserved words.** `lexer::isReservedWord(word)` says whether a name can't be used, for tools that write bob source (bobimport, docs/bobimport.md).
- **Never gives up.** The lexer turns bad input into `invalid` tokens. The parser turns syntax errors into diagnostics plus `Error` nodes and keeps going. You always get a complete stream and a complete tree, even for half-typed code in an editor.
- **Precise positions.** Every node has a byte `range`. Declarations also carry the range of just the name (`nameRange`, `labelRange`, `selectorRange`, `fieldRange`, `partRanges`) for go-to-definition, rename and highlighting. `SourceFile::lineColumn()` converts offsets to 1-based line and column, counting columns in code points.
- **Generic access.** Tools don't have to know every node type:
  - `ast::childrenOf(node)` gives `{role, node}` pairs in source order (`"receiver"`, `"argument"`, `"body"`…);
  - `ast::propertiesOf(node)` gives `{name, value}` string pairs (`"selector"`, `"name"`…);
  - `ast::nodeKindName(kind)` gives a stable kind name.
  - One node can change its children: `(Box of: string)` in an expression is a `Keyword` send until the analyzer finds that `Box` is a type; then its only child is the `TypeMessage`, with the role `"type"` (`KeywordSend::isType`, grammar.md).

  Both dumps are built only from these, so they're always complete.
- **Navigable.** Nodes have `parent` links (set by `parseUnit`) and stable `id`s (`arena->byId(id)`). `ast::findInnermostNode(root, offset)` finds the node under a cursor.
- **Structured diagnostics.** Each `Diagnostic` has severity, range, message and a stable `code` (below), so tools can filter or offer fixes without matching text. Some carry `fixIts`: replace `range` with `replacement` (`sema.setterSyntax` replaces `count:` with `count :=`). A warning can have them too (`sema.blockHoldsSelf`). The text format prints each as a `fix:` line under the caret.
- **No global state.** Everything lives in the objects you create, so parsing several files on several threads is safe.

## Minimal use
```cpp
#include "parser/parser.h"
#include "ast/astDump.h"

std::string text = /* file contents */;          // must outlive `parsed`
bob::DiagnosticEngine diagnostics;
bob::parser::ParsedUnit parsed = bob::parser::parseSource(text, diagnostics);

for (const bob::ast::ChildRef& child : bob::ast::childrenOf(parsed.unit)) {
    // child.role == "item", child.node->kind ...
}
if (auto* cls = bob::ast::nodeCast<bob::ast::ClassDecl>(parsed.unit->items[0])) {
    // typed access when you do know the kind
}
std::string json = bob::ast::dumpAstJson(parsed.unit, nullptr);
```

## Command line (for tools written in other languages)
```text
bobc --syntax-only  file.bob          # diagnostics only, exit code 1 if any error
bobc --dump-tokens  file.bob          # line:column kind "text" per token
bobc --dump-ast     file.bob          # indented text tree
bobc --dump-ast=json file.bob         # JSON tree, schema below
bobc --lint --syntax-only file.bob    # style findings as warnings (lint.* codes, below)
bobc --lint=fix file.bob              # rewrite the file with the fixes, then stop
bobc --fix file.bob                   # analyze, rewrite the file with the diagnostics' fix-its, report the rest, then stop
bobc --serve [--module-path=...]      # an editor's front end: JSON lines on stdin/stdout (docs/serve.md)
bobc file.bob --diagnostics=json      # diagnostics as JSON lines on stderr, with ranges and fix-its (docs/serve.md)
```
JSON node:
```json
{
  "id": 12,
  "kind": "For",
  "role": "statement",
  "range": {"begin": 210, "end": 270, "line": 13, "column": 13, "endLine": 15, "endColumn": 14},
  "properties": {"variable": "i"},
  "children": [ ... ]
}
```

## Diagnostic codes
| Code | Meaning |
|---|---|
| `lex.unexpectedCharacter` | character that can't start a token (`$`, lone `~`, `@` without `[`, non-ASCII outside strings and comments) |
| `lex.unterminatedComment` | `#{` without `}#` |
| `lex.unterminatedLiteral` | string or char literal not closed on its line |
| `lex.unterminatedInterpolation` | a line ends inside a string's `\(…)` |
| `lex.invalidString`, `lex.invalidChar` | bad escape, invalid UTF-8, or a char literal that isn't exactly one scalar |
| `lex.invalidNumber` | unknown suffix, overflow beyond 64 bits, malformed literal |
| `parse.tooDeep` | nested more than 256 levels, or an expression more than 1000 operations high; once per file (grammar.md, "Limits") |
| `parse.expected` | generic "expected X, found Y" |
| `parse.expectedSemicolon` | missing `;` between statements (parsing continues) |
| `parse.expectedType` | a constant where a type is required |
| `parse.expectedBraces` | a control-statement body or case entry without `{ }` (braces are mandatory) |
| `parse.blockInCondition` | an unparenthesised block literal inside an `if`/`while`/`for`/`case` condition |
| `parse.invalidAssignmentTarget` | `:=` after something that isn't a variable, a field or a unary send (a setter) |
| `parse.duplicateParameter` | two message parameters with the same name |
| `parse.messageInPublic` | `msg` in `public { }` or `readable { }`: messages are public already |
| `parse.messageInGeneric` | `msg` directly in a `generic` block: it belongs in a class or an `extends` |
| `parse.messageOutsideClass` | `msg` at the top of a fragment (a source with no `program`/`module` header) |
| `parse.unitExtends` | the pre-phase-19 `extends <unit> { … }` around a unit's own messages; fix-its remove the wrapper and move its lines out (grammar.md, "Unit messages: the old spellings") |
| `parse.unitMessageStatic` | `@[static]` on a unit's own message; the fix-it removes it |
| `parse.oldParameter` | a pre-phase-19 parameter, `label: name:Type`; one per message, with a fix-it for each old parameter giving `label: (name: Type)` (grammar.md, "Parameters: the old spellings") |
| `parse.typeBrackets` | grouping brackets around a type where they aren't needed (`[Point]?`, `x: [array of: int32]`); fix-its remove them (grammar.md, "Brackets in types") |
| `parse.groupWithParameters` | statement group with block parameters |
| `parse.emptyBlockParameters` | `{ [] … }`: a block without parameters has no brackets |
| `parse.oldBlockParameters` | Smalltalk's `{ :a :b \| … }`; write `{ [a, b] … }` |
| `parse.blockTypeLabels` | a block type that labels some of its parameters and not others |
| `parse.duplicateSection` | a second `error`, `pre` or `post` section in a message, or a second guard in a contract section |
| `parse.misplacedSection` | such a section inside a block or statement instead of at the message's top level |
| `parse.sectionParameters` | a section with parameters it can't have: `error` takes at most one, `pre` none, `post` at most one |
| `parse.failColon` | `fail: value`; write `fail value` |
| `parse.ifNeedsElse`, `parse.armValue`, `parse.armStatements`, `parse.conditionalOperand` | an `if` or `case` that gives a value: without `else`, with an empty arm, with statements in an arm, or used as an operand without parentheses |
| `parse.unexpectedOperator` | `?` used outside a type |
| `parse.trailingTokens` | tokens after the unit's closing `}` |
| `parse.blockTypeWord` | a block type without its word, `{ int32 -> bool }`; the fix-it inserts `block ` |
| `parse.tupleTypeWord` | a tuple type without its word, `[int32, string]`; the fix-it inserts `tuple ` |
| `parse.tupleTypeParts` | `tuple [int32]`: one part without a name |
| `parse.oldResultType` | the pre-2026-11-29 `[T]` result; the message gives the `-> T` spelling |
| `parse.unsafeAttribute` | the pre-phase-19 `@[unsafe]`; fix-its move it to the `unsafe` keyword (grammar.md § `unsafe`) |
| `parse.unsafeBlockValue` | `unsafe { … }` used as a block value; write `unsafe ( … )` |
| `parse.invalidPattern` | an array or tuple literal before `:=` that isn't a pattern of names (`[a, 1] := t`) |
| `parse.unnamedTupleElement` | an element without a label in a named tuple literal (`[count: 1, 2]`) |
| `parse.deferBody` | `defer` without a braced body |
| `parse.deferParameters` | a parameter on a plain `defer`, or more than one on `defer ifFailed` |
| `parse.oldFailureHandler` | the pre-phase-19 `send ifFailed: { … }`; the fix-it drops the colon, giving `send ifFailed { … }` (grammar.md, Expressions) |

## Lint (`lint/lint.h`, P12-14)
Style checks on a parsed unit, part of bobSyntax so editors and scripts can run them without the compiler. They're warnings, never errors (`bobc --warnings-as-errors` reports every warning as an error, these too).
- **API:**
  - `lint::lintUnit(parsed, text)` returns `Finding`s: `code`, `range`, `message`, and the `Edit`s that fix it (empty when a comment sits inside the span, so nothing is moved past it);
  - `lint::applyEdits(text, edits)` applies them and keeps everything else byte for byte, line endings included;
  - `lint::attributeRank(name)` gives an attribute's place in the canonical order;
  - `lint::isKnownAttribute(name)` says whether bob reads it anywhere. The analyzer reports any other name as `sema.unknownAttribute`.
- **`bobc --lint`** reports the findings as warnings and goes on compiling. **`bobc --lint=fix`** rewrites the file and stops. A file with syntax errors isn't linted.
- The repository's `.bob` programs are kept clean with `--lint=fix`. `tests/programs/syntax`, the parser's corpus, is left as written.

| Code | Finding | Fix |
|---|---|---|
| `lint.attributeGroups` | a declaration, statement or expression with several `@[…]` groups | one group, in the canonical order: `@[noalloc] @[static]` → `@[static, noalloc]` |
| `lint.attributeOrder` | one group out of order | the canonical order: `@[async, static]` → `@[static, async]` |
| `lint.conditionParentheses` | one pair of parentheses around a whole `if` / `while` condition | removed: `if (n = 0) {` → `if n = 0 {`. Parentheses around part of a condition (`if (a + b) * 2 > c {`) stay |

**The canonical attribute order** is the one interfaces are written in, extended to every attribute. What the declaration is comes first, then how it reaches C, its storage, its layout, and last the switches on how its code is checked or compiled:
1. role: `interface depends source lines reflector runs intrinsic` (an interface's header, and the core) `open static override compiletime constant threadLocal executor mutating async runsOn interrupt deferred protocol default abstract private shareable extensionsInside opaque alias`;
2. C: `extern symbol strings variadic links dll`;
3. storage and locks: `weak unowned atomic mutex spinLock stack heap initialized`;
4. layout: `union packed align bits volatile`;
5. checking and compiling: `keeps holds receiver fails abiFails contract contractFrame unbuildable subclassed unsendable reflect noalloc allocates overflow contracts`. (`unsafe` is a keyword, not an attribute, and comes after the attributes: `@[static] unsafe msg`.)

Unknown names go last, in the order written (and are a compile error, `sema.unknownAttribute`).

## Semantic model (bobSemantic)
`bobSemantic` (`src/semantic`, no LLVM) adds name resolution and types on top of the tree. `bob::sema::analyze(unit, model, diagnostics)` fills a `SemanticModel` whose results are keyed by node id (`expressionTypes`, `typeNodes` (what each written type, and each part of one, resolved to), `localRefs`, `sends` (including the dispatch tier and target of every message send), `fieldRefs`, `selfFieldRefs`, `caseRanges`, `blocks` with each block's captures). `classes` holds every class and protocol with its fields, methods, vtable layout and subclasses. `sema::explainDispatch()` renders the per-send dispatch report behind `bobc --explain-dispatch`. `sema::integerRange()` (`ranges.h`) gives the values an integer expression can have, as code generation uses it to leave out checks that can't fail (docs/semantics.md "Proven ranges"). `sema::breakingChanges()` compares two versions of a bob DLL's interface text and answers, a sentence each, what programs built with the first can't cope with (`sema.breakingChange`). A language server can answer "what type is this?" or "where is this declared?" without the compiler. Details are in `docs/semantics.md`. Semantic diagnostic codes start with `sema.`: for example `sema.undeclared`, `sema.typeMismatch`, `sema.literalOutOfRange`, `sema.missingReturn`, `sema.unknownMessage`, `sema.notInterpolatable`, `sema.unsupported` (a planned feature, with its phase in the message), `sema.setterSyntax` (the old `p count: v`; with a fix-it), `sema.invalidSetter`, and for `@[noalloc]` `sema.noalloc.allocates`, `sema.noalloc.heapObject` and `sema.noalloc.unknownTarget`.

**Allocation effects (phase 16).** After analysis every `MessageInfo` has `noalloc` (declared or required), `mayAllocate`, `allocationReason` (`a → b what`) and `runsBlockParam` (the block parameters it runs). `SemanticModel::borrowedMessages`/`borrowedBlocks` are the functions code generation emits without retain or release. `sema::explainEffects()` renders the report behind `bobc --explain-effects`: one line per message, `may allocate: …`, `noalloc (declared|inferred)`, `, if the blocks it runs are: 'f'`, `, borrows its references (no retain or release)`. Python has them as `Message.is_noalloc`, `may_allocate`, `allocation_reason` and `runs_blocks`.

A setter send `p count := v` is a `Keyword` node with selector `count:=` (one part range, covering `count :=`), and a setter declaration is a `Message` with kind `setter`.

**`async` and `ifFailed { }` (phase 19, D8).** `async x foo` is an `AttributedExpr` with property `async=true` and no attributes. `send ifFailed { [e] … }` is a `Keyword` node with selector `ifFailed` and property `failureHandler=true`: the failing send is its receiver, the block its one argument, and its send kind is `failureHandler`. The codes are `sema.asyncUnmarked` (a send of an `@[async]` message without the mark; the fix-it adds `async `, or `(async …)` around a send that is another send's receiver) and `sema.asyncMark` (the mark on anything else; the fix-it removes it).

**`if` expressions (phase 19, D17).** `x := if c { a } else { b }` gives an `IfExpr` node (`IfExpr` in dumps) with children `condition`, `then` and `else`; `else` is another `IfExpr` for `else if`, and an arm that leaves is a `Fail` node. Its type is `SemanticModel::typeOf()` like any expression's; it isn't a send. Parse codes: `parse.ifNeedsElse`, `parse.armValue`, `parse.armStatements`, `parse.conditionalOperand` (fix-its insert the parentheses); analyzer codes: `sema.armValue`, plus `sema.typeMismatch`/`sema.cannotInfer` for the arms' type. A `case` used as a value is a `CaseExpr` node whose one child, `cases`, is an ordinary `Case` (`CaseStmt`): each entry's `body` is a `Block` whose only statement is the arm's value (its `param` a payload binding), and the `else` child is the else arm's value rather than a group. `model.caseRanges` and `exhaustiveCases` are keyed by those inner nodes, as for the statement. The `ifTrue:` family on a `bool` is `sema.oldIfTrue` and `b not` is `sema.oldNot` (P19-04c); their fix-its (given only when the analyzer has the source text, `AnalyzeOptions::source`) rewrite them to `if` statements, `if` expressions and `isFalse`. Such sends still get send kind `inlineIf` (and `boolNot` for `not`; `isFalse` is a `coreCall` since P29-04), so a tool sees their blocks analysed, but no program containing one compiles.

**Every block is a function (phase 19, D4, P19-01).** An inlined block's `return` leaves the block, and a block answers only through `return`. The codes, with fix-its when the analyzer has the source text (`AnalyzeOptions::source`): `sema.missingBlockValue` (a block that must give a value can reach its end; fix-it `return …;` when it ends in an expression), `sema.blockWithoutEffect` (E2: a block whose only statement just works out a value; fix-it `return …;` where its result is inferred), `sema.jumpLeavesBlock` (`break`/`continue` leaving a block; a statement-level loop send gets a `for` fix-it), `sema.returnInNilBlock` (a `return` in a block of a statement-level `ifNil:`/`ifNotNil:`; fix-it to `if x = nil` / `if x <> nil`, the parameter renamed to `x`), and `sema.failInBlock` (now for inlined blocks too). `sema.clauseValueAfterStatements` (design §3.5a E1) is an `ifFailed { }` clause with statements followed by a value. `x ifNil: default` has send kind `optionalOr`.

**Sends that answer their receiver (phase 19, D16, P19-07).** When a message has no result and the send's value is used, `SendInfo::answers` is the type of that value (the receiver's, or `Class of: C` for a class-side message) and `typeOf()` gives the same; `SendInfo::resultType` stays `void`, as the message declares. It's null for a send used as a statement. `sema::sendReceiver()` gives a send's receiver node. `--explain-dispatch` adds "answers its receiver", and Python has `Send.answers_receiver`. `sema.noInstance` reports a used value where there's no instance to answer.

**Class values (phase 24, P24-04).** `Class of: C` is `TypeKind::classObject` with `inner` C; plain `Class` has no `inner` (`sema::isClassValue()` tells them apart). A class's name used as a value has that type and is in `SemanticModel::classValues`; as a send's receiver it's still `meta`. Sends to one are `classStaticCall`, `classVtableCall` or `constructObject`. Codes: the usual ones (`sema.missingConstructorArgument`, `sema.overrideMismatch`, `sema.unknownMessage`, `sema.expectedType`), at the send. Python has `Type.instance`.

**`supports:` (phase 25, P25-01).** `x supports: T` is `SendKind::objectSupports` with `classInfo` T. A read it narrows has the type its use needs in `expressionTypes`, and every type it's known to have in `SemanticModel::supportedReads`; completion offers the messages of all of them. Codes: `sema.supportsType`, `sema.alwaysSupports`, `sema.neverSupports`, and `sema.supportsNeedsParentheses` with a fix-it.

**`case` over classes (phase 25, P25-02).** The entries' labels are names, recorded in `nameDeclarations` like any other. `SemanticModel::caseRanges` gives each label's class in `CaseRange::classInfo`. An entry's `[c]` is a parameter of its `BlockInfo`.

**A bare `fail;` (phase 20, P20-03).** A `Fail` node without a `value` child. When it's valid, `FailStmt::lowered` is a synthetic `Identifier` that reads the caught error (its node lives in the model, not in the tree), and `FailStmt::error()` gives whichever the statement fails with. Codes: `sema.failValue` and `sema.declaredFailure` for a message that breaks its `@[fails: T]`.

**Several error types in one section (phase 20, D9, P20-01b).** `MessageInfo::sectionErrors` lists the types that reach a message's `error` section (Python `Message.section_errors`). With more than one, `[e]` has a hidden payload enum type named `A or B` (`sema::isErrorUnion()`), kept in `SemanticModel::errorUnions` and never in `enums`. A `case` whose entries name types is an ordinary `Case` node; each entry's own `e` is a local in its block's `BlockInfo::params`, though the block declares no parameter. `model.singleErrorCases` marks such a `case` over only one possible type. Codes: `sema.errorTypes`, `sema.caseLabelNotType`, `sema.neverFailsWith`.

**Running blocks (phase 19, D18).** `b run`, `b run: x` and `b run: [x, y]` are ordinary `Unary`/`Keyword` nodes whose send kind is `blockInvoke` (or `cFunctionInvoke`), with op `run`. For a list, the AST keeps the `Array` (or `TupleLiteral`) node as the send's one argument, but no send info or type is recorded for it: `SendInfo::arguments` holds the nodes the block actually receives (the list's elements), and code generation and the escape analysis read those. `sema.blockValue` reports the old `value…` spellings on a block or C function pointer, with a fix-it to `run` / `run:` / `run: [x, y]`; wrong argument counts are `sema.blockArity`. A labelled block type (`block { width: int32, height: int32 -> int32 }`) is a `BlockType` with a `labels` property (comma-joined); a mix of labelled and unlabelled parameters is `parse.blockTypeLabels`, and a label the analyzer refuses (`run`, a repeat, any label on a `cFunction`) is `sema.blockLabel`. The shorthand send `area width: 3 height: 4` is a `Keyword` node with send kind `blockInvoke`; its arguments are passed as they are. `{ … } context: [count: 0]` is a `Keyword` node (selector `context:`, the `Block` as its receiver, a `TupleLiteral` as its argument) with send kind `blockContext`; `SemanticModel::blockContexts` maps its id to the entries' names, hidden locals (named `" context<id>.<name>"`, so they never clash with a written name) and initializers. Its errors are `sema.blockContext`. `sema::capturedName()` gives such a local's entry name. For a block literal (`SemanticModel::blockOf`), `sema::blockRepresentation()`, `blockEscapes()` and `captureHolding()` answer what `b meta representation`, `escapes`/`escapeReason` and `context` answer in source; `query::Session::blocks()` lists the unit's block literals in source order (Python `Unit.blocks`, `Block`).

**Tuples (phase 17).** The codes are:
- `sema.invalidTuple`: a type mixing named and unnamed elements, or repeating a label;
- `sema.wrongElementCount`: a literal or pattern with the wrong number of elements;
- `sema.notATuple`: destructuring something that isn't a tuple;
- `sema.severalResults`: `return a, b;`.

Label order and named-from-unnamed conversion use `sema.typeMismatch`. A tuple literal's send kind is `tupleLiteral`. Python's `Type.kind` is `"tuple"`, and `Type.elements` gives `(label, Type)` pairs.

**Scoped cleanup (phase 18).** `destroy`: `sema.invalidDestroy`, `sema.destroyNotSendable`, `sema.destroyKeepsSelf`, `sema.noCopy` (copying a class with a `destroy`). `defer`: `sema.deferLeaves` (`return`, `fail`, `break` or `continue` out of its body), `sema.deferNeverFails` (warning: a `defer ifFailed` where nothing can fail). Each `LocalInfo` has `scope`, the statement list (or `for` loop) whose end releases it; `SemanticModel::scopeParents` nests them. `MessageInfo::isDestroy` and `ClassInfo::destroyMessage` mark the message.

**`Target` and conditions decided when compiling (TG-01, TG-02).** A message of `Target` is `SendKind::constant`, with its answer in `SendInfo::constant`. `SemanticModel::decidedCondition()` says which way an `if` condition, or the left side of an `and` or `or`, was decided (`isConstant` is false when part of it still has to run), and `decidedCases` gives the entry a decided `case` always takes. `SemanticModel::unusedSides` lists the sides that never run, each with why; `--explain-dispatch` writes `not compiled: …` for them. Tools get the answers of the document's own platform (above, "The contract").

## Node kinds
`Unit Import Use Namespace Section Class Record Extends Generic GenericParam Requires Enum EnumMember TypeAlias FieldGroup Field Message Param Attribute VarDecl Assign Return Fail Defer ErrorSection ContractSection ExprStmt Group If While For Loop Break Continue Case CaseEntry Int Real String InterpolatedString Char Bool Nil Self Super Ident FieldAccess Array TupleLiteral Destructuring PatternElement Block BlockParam Unary Binary Keyword AttributedExpr IfExpr CaseExpr Type Optional Tuple TupleElement TypeMessage BlockType Error`. A `TupleLiteral` has a `labels` property (comma-joined) and its elements as children. A `Defer` has a `when` property (`always` or `ifFailed`) and its `block` child. A `Destructuring` has children `pattern` (`PatternElement`s, each with `label` and `name`) and `value`. A `For` over a pattern has `pattern` children and no `variable`. After analysis, a `For` over a class's `do:` (D19) has its `ForStmt::lowered` field set to the `Keyword` send `subject do: { [x] body }` that the loop runs as; its children are then `type` (when written), `iterable` and `lowered` (the body's statements are under the send's `Block`), instead of `type`, `iterable` and `body`. The send and its nodes belong to `SemanticModel::syntheticNodes`, with ids from `0x40000000` up, so they aren't in the unit's arena; a parse-only tree never has `lowered`. Type positions produce `Type`, `Optional`, `Tuple`, `TypeMessage`, `BlockType` (children `param` and `result`), or constant expressions as arguments of a `TypeMessage`. A `FieldGroup`'s children are `field` (a `Field`) and, in a `private { }` group, `message` (a private `Message`). A `TypeAlias` has `storage`, `type` and, for a handle with a base (`opaque inherits HGDIOBJ`), `inherits`. An `EnumMember` has `value` (`red := 1`) or `payload` (a payload member's type, `number: int64`).
