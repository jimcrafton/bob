# `bobc --serve`: the front end as a server

Status: built 2026-12-21 (first slice: documents, diagnostics, outline, definition, hover). Asked for by the codetools++
IDE (cpp_codetools `docs/ide-bob-plan.md`, phase B-3); usable by any editor.

`bobc --serve` reads requests on stdin and writes answers on stdout, one JSON object per line (UTF-8, `\n`; a
`\r` before it is ignored). It parses and analyzes with `bobSyntax` and `bobSemantic` only: no code generation and no
compile-time evaluation, so diagnostics that come from running compile-time code (`compiletime::evaluate`) are not
reported. It ends at the end of stdin, or after `exit`.

The code is `src/serve` (`bobServe`, no LLVM): `serve::Workspace` holds the documents and answers in plain structs
(so Python can bind it later), `serve::Server` is the JSON loop around it.

## Messages
- Request: `{"id": 7, "method": "definition", "params": {...}}`. `id` is any number or string, echoed back.
- Answer: `{"id": 7, "result": ...}` or `{"id": 7, "error": {"code": "serve.unknownDocument", "message": "..."}}`.
- Notification from the client: a request without `id` (no answer). `open`, `change` and `close` are normally sent
  this way.
- Notification from the server: `{"method": "diagnostics", "params": {...}}`.

Requests are handled in order on one thread. While a request runs, newer `change`s for the same document replace older
ones that are still queued, so typing fast analyzes only the latest text.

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
| `outline` | `path` | `{"items": [item...]}` |
| `definition` | `path`, `line`, `column` | `{"locations": [{"path", "range"}...]}`, empty when nothing is there |
| `hover` | `path`, `line`, `column` | `{"range", "text"}` or `null` |
| `shutdown` | none | `null` |
| `exit` | none | (the server ends) |

**Options** (`initialize` sets the defaults; `open` may override them per document):
`modulePaths` (array of folders, searched after the document's own folder, as `--module-path=`), `profile`
(`"hosted"`, `"freestanding"`, `"uefi"`), `entry` (as `--entry=`), `reflectMax`, `contracts` (`"on"`/`"off"`).

**Diagnostics**: `{"path", "version", "diagnostics": [...]}`, each `{"range", "severity": "error" | "warning" |
"note", "code", "message", "fixes": [{"range", "text"}...]}`. `version` is the document version they were computed
for; a client drops them when it has sent a newer one. They are pushed after `open` and after the last queued `change`.

**Outline items**: `{"kind", "name", "detail", "range", "nameRange", "children": [...]}`. Kinds: `unit`, `import`,
`namespace`, `class`, `protocol`, `record`, `enum`, `member` (an enum member), `type` (an alias or handle),
`extends`, `field`, `message`, `section` (`public { }` / `private { }` field groups and unit sections). `detail` is a
field's type or a message's result, as written.

**Definition** finds what the name under the position declares or refers to: a local or parameter, a field, the
message a send reaches (its `selectorRange`), a class, record, enum or alias named in a type, an enum member, a
constant. A declaration in an imported module points into that module's interface (`.bobi`); the client may map it to
the module's source.

**Hover** text is plain, one or more lines: the declaration's kind and signature with its type
(`local count: int32`, `msg Shape>>area -> float64`, `class Rectangle : Shape`), and for a send how it is dispatched
(`static call`, `itable slot 2`, ...).

## Errors
`serve.parse` (a line that isn't JSON), `serve.request` (a missing or wrong param), `serve.unknownMethod`,
`serve.unknownDocument` (a path that wasn't opened). An error never ends the server.

## Not yet
- Unsaved text of an imported module: importers see the module's last built interface (`.bobi`), not the buffer.
- `references`, `rename`, `complete` (B-4), dispatch and effects views (B-5).
- Incremental analysis: each change parses and analyzes the whole unit again.
