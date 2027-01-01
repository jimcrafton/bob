# `bobc --serve`: the front end as a server

Status: built 2026-12-21 (documents, diagnostics, outline, definition into module sources, hover, open modules as
importers' interfaces, complete); `classes` 2026-12-24; on top of `bobTooling` since 2026-12-25; `references` and `rename`
2026-12-26; `semanticTokens` 2026-12-28. Asked for by the codetools++ IDE (cpp_codetools `docs/ide-bob-plan.md`, phase B-3); usable by any editor.

`bobc --serve` reads requests on stdin and writes answers on stdout, one JSON object per line (UTF-8, `\n`; a
`\r` before it is ignored). It parses and analyzes with `bobSyntax` and `bobSemantic` only: no code generation and no
compile-time evaluation, so diagnostics that come from running compile-time code (`compiletime::evaluate`) are not
reported. It ends at the end of stdin, or after `exit`.

The questions and answers are `bob::tooling::Workspace`'s (`src/tooling`, plain C++ structs). `src/serve` (`bobServe`) is only
the JSON loop around it: `serve::Server`. Neither needs LLVM. A tool written in C++ can link `bob::tooling` instead of
running a process ([tooling.md](tooling.md#editors-and-ides-bobtooling)); it gets the same answers.

## Messages
- Request: `{"id": 7, "method": "definition", "params": {...}}`. `id` is any number or string, echoed back.
- Answer: `{"id": 7, "result": ...}` or `{"id": 7, "error": {"code": "serve.unknownDocument", "message": "..."}}`.
- Notification from the client: a request without `id` (no answer). `open`, `change` and `close` are normally sent
  this way.
- Notification from the server: `{"method": "diagnostics", "params": {...}}`, and `{"method": "error", "params": {"code",
  "message"}}` for a line that isn't JSON or a notification that failed.

Requests are handled in order on one thread. An `open` or `change` that already has a newer `open`, `change` or `close` of
the same document queued behind it is applied without its diagnostics being pushed. Nothing is analyzed until something
asks, so typing fast analyzes only the latest text. A queued message that will be refused doesn't count as a newer one.

## Positions
A position is `{"line": 3, "column": 5}`, 1-based, columns counted in code points (as `SourceFile::lineColumn` and
bobc's text diagnostics). A range is `{"line", "column", "endLine", "endColumn"}`, end exclusive. Answers also carry
`offset` / `endOffset` (UTF-8 bytes from the start of the text) for clients that want them.

## Methods
| Method | Params | Result |
|---|---|---|
| `initialize` | `options` (below), all optional | `{"name": "bobc", "version": "0.1.0", "methods": [...]}` |
| `open` | `path`, `text`, `version` (number), `options` | none; diagnostics follow |
| `change` | `path`, `text` (the whole text), `version` | none; diagnostics follow |
| `close` | `path` | none |
| `diagnostics` | `path` | the same object the notification carries |
| `outline` | `path` | `{"version", "items": [item...]}` |
| `classes` | `path` | `{"version", "types": [type...]}` |
| `semanticTokens` | `path` | `{"version", "tokens": [{"range", "kind", "modifiers": [...]}...]}` |
| `definition` | `path`, `line`, `column` | `{"locations": [{"path", "range", "interface"?}...]}`, empty when nothing is there |
| `source` | `path` | `{"text"}`: the text behind a `bob:` path that `definition` answered; `serve.unknownSource` for any other |
| `hover` | `path`, `line`, `column` | `{"range", "text"}` or `null` |
| `complete` | `path`, `line`, `column` | `{"version", "range", "receiver", "items": [{"name", "kind", "detail"}...]}` |
| `references` | `path`, `line`, `column`, `includeDeclaration` (default `true`) | `{"references": [reference...], "notSearched": [module...], "notAnalyzed": [path...]}` |
| `prepareRename` | `path`, `line`, `column` | `{"range", "placeholder"}` or `{"refusal"}` |
| `rename` | `path`, `line`, `column`, `newName` | `{"files": [{"path", "version", "edits": [{"range", "newText"}...]}...]}` or `{"refusal"}` |
| `shutdown` | none | `null` |
| `exit` | none | (the server ends) |

**Options** (`initialize` sets the defaults; `open` may override them per document):
`modulePaths` (array of folders, searched after the document's own folder, as `--module-path=`), `profile`
(`"hosted"`, `"freestanding"`, `"uefi"`), `entry` (as `--entry=`), `reflectMax` (`"none"`, `"identity"`, `"introspect"`
or `"invoke"`, as `--reflect-max=`), `contracts` (`"on"`/`"off"`). An option that is left out keeps its default. The
first defaults are what `bobc --serve` was started with: `--module-path=`, `--profile=`, `--entry=`, `--reflect-max=`
and `--contracts=`.

There is no option for the target. A document is read for the system of the platform folder it's in
(`platform/linux/…`), else for the one `bobc` runs on: `Target` answers for that system, and imports are looked for in
its platform folders ([tooling.md](tooling.md#the-contract), "Platforms").

**Diagnostics**: `{"path", "version", "diagnostics": [...]}`, each `{"range", "severity": "error" | "warning" |
"note", "code", "message", "fixes": [{"range", "text"}...]}`. `version` is the document version they were computed
for; a client drops them when it has sent a newer one. They are pushed after `open` and after the last queued `change`,
and for each open document that imports one being opened, changed or closed (below).

**Outline items**: `{"kind", "name", "detail", "range", "nameRange", "children": [...]}`. Kinds: `unit`, `import`,
`namespace`, `class`, `protocol`, `record`, `enum`, `member` (an enum member), `type` (an alias or handle),
`extends`, `field`, `message`, `section` (`public { }` / `readable { }` / `private { }` field groups and unit sections), `generic` (a
generic block, named by its blanks: `[T: type]`) and in it `requires` (named by its blank). `detail` is a
field's type or a message's result, as written; also a class's superclass, an enum's storage type, a member's payload
type, an alias's type, an import's version and, for the `unit`, `program`, `module`, `lib` or `fragment`. `version` is the
document version the outline describes.

**Classes** lists every class, protocol, record and enum the document declares (not imported ones), in source order, for
a class view (codetools `docs/class-view-plan.md` §7). `range` and `nameRange` mean the same as in the outline.
- A type: `{"kind", "name", "open", "module", "namespace", "range", "nameRange", "base", "protocols": [...], "fields": [...],
  "messages": [...]}`. `kind` is `class`, `protocol`, `record` or `enum`; `open`: a class other modules may inherit (`@[open]`). `module` is the unit's name (a program's too);
  `namespace` is the path inside it, or empty. `base` is what it `inherits` (a type use, below) or `null`; a protocol's
  is the protocol it refines. `protocols` are type uses. An enum's members are in the outline. A class of a generic
  block also has `blanks`, as written: `["T: type", "size: int32"]`.
- A field: `{"name", "access", "range", "nameRange", "type"}`; `access` is `public`, `readable` or `private` (a record's are
  public). Inherited fields are listed only on the class that declares them.
- A message: `{"selector", "access", "side", "abstract", "open", "overrides", "implements", "extension", "range", "nameRange",
  "parameters": [{"keyword", "name", "range", "nameRange", "type"}...], "returnType"}`.
  - `side` is `class` (`@[static]`, `@[extern]`) or `instance`. `returnType` is `null` when there is no result.
    `keyword` is `at:`, or empty for a binary message or a setter.
  - `abstract`: it has no body: a protocol message without a default, or a class's abstract one. `overrides`: it replaces
    a superclass's message or a protocol's default. `implements`: a protocol the type conforms to declares it, or a
    superclass does without a body. `abstract` and `implements` can only be true on the instance side.
  - `open`: subclasses in other modules may override it (`@[open]`, or open because its class is).
  - `extension`: written in an `extends T { }` of a `T` declared in the same document, so its `range` is outside the
    type's. Protocols such an `extends` adds are in `protocols`.
- A type use: `{"text", "range", "resolved", "optional"}` and either a container or a name. A field's or parameter's
  also has `attributes`, the declaration's own as text without the `@[ ]`: `["weak"]`, `["unowned"]`, `["align: 16"]`.
  - `text` is the source. `optional` is true for `T?`, and the rest describes `T`.
  - A container: `container` is `array`, `fixedArray` (`array of: T by: I`), `dictionary`, `hashtable`, `set`,
    `pointer`, `slice`, `port`, `task` or `class` (`Class of: T`). `value` is the type use of its elements or values, or
    of the class. `key` is a hashtable's key
    or a fixed array's index.
  - A name: `name`, `kind`, `module` and `namespace` (empty when built in). `kind` is `class` or `protocol` (a
    reference, which ARC owns), `record` or `enum` (a value), `type` (a distinct type, named subrange or handle),
    `tuple`, `block` (or a `cFunction`), `range` (a subrange written in place), `blank` (the `T` of a
    generic block) or `builtin`. A filled-in generic class has its plain name, `Vector`; `text` has all of it.
  - An alias (`@[alias] type Shapes := array of: Shape;`) gives what it stands for: `text` is `Shapes`, `container` is
    `array`. The parts have no `range`, since they aren't written there.
  - `resolved` is false when the compiler couldn't resolve it; that is never an error of the request. What is written
    keeps its shape: `array of: Missing` is an `array` whose `value` is `Missing`, both unresolved. An unresolved name
    has an empty `kind`.
- While the document has a syntax error it isn't analyzed: types are listed from the syntax with nothing resolved, no
  `overrides` / `implements`, and without extensions. A client can keep its last answer until the next clean one.

**Definition** finds what the name under the position declares or refers to: a local or parameter, a field, the
message a send reaches (its `selectorRange`), a class, record, enum or alias named in a type, an enum member, a
constant. A declaration in an imported module points into the module's source when the source can be found, with
`interface: {"path", "range"}` giving the place in the `.bobi` as well. Otherwise it points into the `.bobi`.
- A message of a scalar type (`a + b`, `n min: 3`) is declared in bob's core, which is no file: its path is
  `bob:core/scalar.bob` (`bob:core/containers.bob` for `sort` and `sort:`). Ask `source` for the text and show it read-only; don't `open` it.
- The source is the `source:` its `.bobi` records. bobc writes that, absolute, in every interface since 2026-12-21:
  `@[interface: "...", depends: "...", source: "C:\\work\\tiles.bob", ...]`. It is not part of the fingerprint.
- Else it is `<module>.bob` in the importer's folder or a module path, their platform folders first.
- The name in an `import` gives the start of the module's `.bobi`.
- The declaration is matched by its path of names (class, then message or field), sections skipped. An open document's
  current text is used over the file.

**Open modules as interfaces.** An open `module` / `lib` document is what other open documents import, not its last
built `.bobi`. Its interface is written in memory from its current text (`writeInterface`, the same text bobc would
write) and passed in `AnalyzeOptions::interfaces`.
- When it is opened, changed or closed, the open documents that import it, directly or through another open module,
  are analyzed again and their diagnostics pushed. That includes one whose `import` wasn't found before.
- On close they go back to the `.bobi`.
- Modules that import each other don't see each other's open text: each reads the other's `.bobi`, or doesn't find it.
- Of two open documents with the same module name, the one in the platform folder that fits the importer best is
  imported, and of two that fit equally the one whose path sorts last. One in another system's platform folder isn't
  imported at all.
- A unit whose interface can't be written leaves its importers on the `.bobi`.

**Complete** at a position, filtered by the word typed so far (`range`, which a chosen `name` replaces):
- After a receiver and a space (`item |`, `item co|`): the selectors of the receiver's static type. That is the class's
  messages, its superclasses' and protocols' (private ones left out), extensions' and the built-in ones
  ([semantics.md](semantics.md#built-in-messages)); a type name gives its class side, and an enum's its members. An
  `@[atomic]`, `@[mutex]` or `@[spinLock]` field gives the messages of the lock. Kind `message` or `member`.
  `receiver` is the receiver's type (empty for names in scope), so a client that asks on its own after a space shows
  only selectors.
- The receiver is what a unary message there would go to: in `a foo: b |` and `a + b |` it is `b`, in `(a + b) |` the sum.
- Otherwise the names in scope: parameters, locals declared before the position (blocks' too), fields up the class
  chain, `self` / `super`, the program's messages, the unit's classes, records, enums and imported modules, generic
  classes (`detail` is `generic [T: type]`), the blanks of a generic block around the position, and the
  built-in types that understand a message (`Console`, `string`; not `File` in a freestanding program).
- `kind`: `message`, `local`, `parameter`, `field`, `class`, `protocol`, `record`, `enum`, `member`, `type`
  (a built-in one), `module`.
  `detail`: the type, or `Class>>selector -> result`.
- **While typing.** With a syntax error in the text, the answer comes from a private copy in which the statement at the
  position is finished: a name where an expression is missing, then the closing brackets and `;`. Other statements and
  members that don't parse are left out of the copy. The document's own diagnostics, version and classes don't change.
  The copy is analyzed once per word, not once per letter.
- Not listed: `meta`, `address`, a class's `class`, `isOnStack`, `supports:` and accessors, and an enum name's `count`, `first`, `last`,
  `fromValue:` and `do:`. Nothing is listed when no copy parses, or in a string or comment of a text with a syntax error.

**Semantic tokens** say what each identifier in the document is, in order and never overlapping
([tooling.md](tooling.md#semantic-tokens) says what each kind covers and what has no token). `kind` is `class`, `protocol`,
`record`, `enum`, `enumCase`, `alias`, `distinctType`, `message`, `classMessage`, `field`, `local`, `parameter`, `blockParameter`,
`constant`, `module` or `namespace`. `modifiers` has any of `declaration`, `readonly`, `mutating` and `abstract`, in that order.
With a syntax error the answer is what is known of the lines that haven't changed since the document's last text without one;
`version` is still that of the text the ranges are in.

**References** lists every use, in the open documents, of what the name under the position stands for; a message stands for
its whole family ([tooling.md](tooling.md#references-and-the-symbols-behind-them) says what that is, and what each kind
means). A reference is `{"path", "range", "kind", "parts": [range...]}`. `kind` is `declaration`, `read`, `write`, `send`,
`override`, `implements`, `typeUse` or `import`. `parts` are the pieces of the name (`at: 1 put: x` has two) and `range` is
the first. `"implied": true` marks a `do:` that a `for` sends without writing it. `notSearched` names modules that may have
more but aren't open as source, `notAnalyzed` open documents that may but have a syntax error or can't import the module.

**Rename** ([tooling.md](tooling.md#rename) has the rules). `prepareRename` gives the piece of the name at the position and,
as `placeholder`, the whole name, which is also what `newName` takes: `at:put:` for a keyword message. `rename` changes no
document. It gives every edit or none: `files` in order of path, each with the `version` its edits are for, the edits
sorted and apart, all counted from that text. No files means the name is the same. A refusal is `{"code", "message",
"location": {"path", "range"}}`, the location only when something particular is in the way. It's a result, not an error of
the request.

## `bobc --diagnostics=json`
For batch compiles: diagnostics go to stderr as one JSON object per line, written by the same code as the server's
(`tooling::problemsOf`, `serve::diagnosticLines`). Each is `{"path", "range", "severity", "code", "message", "fixes":
[{"range", "text"}...]}`. The `N errors` line stays as text. A note is a line of its own with severity `note` and its
location: bob reports notes as diagnostics of their own, not attached to an error. `--diagnostics=text` (the default)
is the old format. The driver's own errors (`bobc: error: input file ... not found`) stay text.

**Hover** text is plain, one or more lines: the declaration's kind and signature with its type
(`local count: int32`, `msg Shape>>area -> real64`, `class Rectangle : Shape`, `generic class Vector [T: type]`), and for a send how it is dispatched:
its `SendKind`'s name, and the slot when it has one (`directMethodCall`, `vtableCall, slot 2`, ...). Where nothing is named it's the
type of the innermost expression there (`type int32`).

## Errors
`serve.parse` (a line that isn't JSON), `serve.request` (a missing or wrong param), `serve.unknownMethod`,
`serve.unknownDocument` (a path that wasn't opened), `serve.unknownSource` (`source` for a path that isn't part of bob) and
`serve.internal` (an exception, its text as the message: a bug in bob). An error never ends the server. One that has no
request `id` to answer is sent as an `error` notification.

Numbers are checked, not rounded or cut off: `line` and `column` are whole numbers from 1 to 4294967295 (a place past the
end of the text is no error), and `version` is a whole number from -9007199254740991 to 9007199254740991, 0 when it's
missing or isn't a number at all. Anything else is `serve.request`, and an `open` or `change` refused for it changes nothing.

## Not yet
- Dispatch and effects views (B-5).
- Incremental analysis: each change parses and analyzes the whole unit again. Each analysis also writes the interface
  of every open module it imports (cached per text).
