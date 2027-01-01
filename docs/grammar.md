# bob grammar (as implemented)

This is the grammar the `bobSyntax` parser accepts, as of 2027-01-01. `docs/design.md` §3–§4 says *why*; this file says *exactly what parses*. Notation: `[x]` optional, `{x}` zero or more, `|` alternatives, `'x'` literal token.

## Lexical structure

| Token | Form | Notes |
|---|---|---|
| identifier | `[A-Za-z_][A-Za-z0-9_]*` | ASCII only |
| keywordSelector | identifier immediately followed by `:` (not `:=`) | `at:` is one token. `at :` is identifier + colon |
| integer | `123`, `1_000_000`, `0x7F`, `0b1010`, optional suffix `i8…i128`, `u8…u128` | `10u8` |
| real | `3.25`, `1e-9`, `2.5e+3`, optional suffix `r32`/`r64` | `3.0r32`. An integer with an `r` suffix is a real (`2r64`) |
| version | three or more dot-separated integers: `1.4.11` | only meaningful in unit headers and imports |
| string | `"…"` | escapes `\n \t \r \0 \\ \" \' \u{1F600}`. Must be valid UTF-8, no raw newlines |
| interpolated string | `"a \(x) b \(y) c"` | split into `stringHead` (`"a \(`), the expression's tokens, `stringMiddle` (`) b \(`), more tokens, and `stringTail` (`) c"`). The lexer counts parentheses inside each `\(…)`, so `\((a + b) * 2)` closes at the right `)`; strings nest (`"\("in \(n)")"`). `\\(` is a backslash then `(`. The line ending inside an interpolation is `lex.unterminatedInterpolation` |
| char | `'…'` | exactly one Unicode scalar value after escapes |
| binaryOperator | `<=` `>=` `<>`, or one of `+ - * / % & \| ^ < > = ?` | maximal munch over that set. There are no `<< >> == ~= ??` operators: `<<` lexes as two `<`, and `~` is an invalid character. `&`, `^` and `\|` lex, but they're `parse.unexpectedOperator` ("bitwise operations are words"); none of them has any use in the language. `and`, `or`, `xor`, `shl` and `shr` are reserved words that act as binary operators |
| arrow | `->` | introduces a result type (messages, block types). Checked before the operators, so `a - -1` and `a >- 1` are unaffected; `-` followed by `>` is never valid in an expression |
| punctuation | `:=` `:` `;` `,` `.` `(` `)` `{` `}` `[` `]` `@[` | |
| comments | `# …` to end of line, `#{ … }#` block (not nested) | trivia |

**Reserved words** (never identifiers): `return fail defer self super nil true false and or shl shr if else while for in loop break continue case xor`. A reserved word is never a selector part either: `fail:` lexes as `fail` then `:`.

**Contextual words** are ordinary identifiers that only mean something at the start of a declaration: `program lib module import use interface implementation namespace class record enum type extends inherits implements public readable private msg generic requires`. So `obj class` is a unary send, and `msg` or `type` can be variable names.

The token stream is **lossless**: whitespace, newlines and comments are trivia attached to the following token (file-trailing trivia belongs to `endOfFile`), and `reconstructSource()` reproduces the input byte for byte, including a UTF-8 BOM. Bad input produces an `invalid` token plus a diagnostic, and lexing continues.

## Units
```text
unit        = [attributes] [header] '{' {item} '}'
header      = ('program' | 'lib' | 'module') qualifiedName [',' version] {import | use}
import      = 'import' qualifiedName [',' version] ';'
use         = 'use' [identifier ':='] qualifiedName ['{' identifier {',' identifier} '}'] ';'
                                                       # use io.net;  use io.net { Socket };  use n := io.net;
version     = versionLiteral | realLiteral | integerLiteral
qualifiedName = identifier {'.' identifier}
```
A unit without a header is a *fragment* (`{ … }`), as in scratch-lang's tests. Anything after the unit's closing `}` is `parse.trailingTokens`.

**`import` brings a module in; `use` only shortens names** (design §11.5a, D8.3). `import x;` loads the compiled module `x` (its `.bobi`), and nothing else does. `use` never loads anything: it opens a namespace that is already there, from an import or from the unit itself.

`use` lines are `Use` nodes in the unit's `uses` list, after its `imports`: `path`, and either `alias` (`use n := a.b;`) or `selective` with `names` (`use a.b { X, Y };`). A name list isn't allowed with an alias. `use` is only special in the header, followed by a name. Mixing the two up gets a hint from the analyzer: `use x;` where no import provides `x` asks "did you mean 'import x'?", and `import x;` where `x` is one of the unit's own namespaces says namespaces are opened with `use`.

## Items (unit and namespace level)
```text
item        = [attributes] ( section | namespace | class | record | enum | typeAlias | extends | generic | message | statement )
section     = ('interface' | 'implementation') '{' {item} '}'     # a module's sections: UnitSection (isInterface)
namespace   = 'namespace' qualifiedName '{' {item} '}'
class       = 'class' identifier ['inherits' typeName [typeArguments]] ['implements' typeName [typeArguments] {',' typeName [typeArguments]}]
              '{' {classMember} '}'
classMember = [attributes] ( ('public' | 'readable') '{' {field} '}' | 'private' '{' {field | [attributes] message} '}' | message )
              # a message in 'public { }' or 'readable { }' is parse.messageInPublic: messages are public already
typeArguments = keywordSelector typeTerm { keywordSelector typeTerm }   # `inherits Vector of: int32`: a TypeMessage
record      = 'record' identifier ['inherits' typeName [typeArguments]] '{' {field} '}'
extends     = 'extends' typeName ['implements' typeName {',' typeName}] '{' {[attributes] message} '}'
enum        = 'enum' declName '{' {enumMember} '}'
enumMember  = identifier [':=' expression] ';' | keywordPart type ';'   # `red := 1;` or a payload member `number: int64;`
typeAlias   = 'type' declName ':=' type ['inherits' typeName] ';'   # a handle's base: `opaque inherits HGDIOBJ`
declName    = identifier [':' typeTerm] | keywordSelector typeTerm   # `PciClass : uint8` or `PciClass: uint8`
field       = [attributes] keywordPart type [':=' expression] ';'
keywordPart = keywordSelector | identifier ':'
```
A `msg` at unit level is the unit's own message (design §3.6, D6), a `MessageDecl` in the unit's (or its section's) items. In a namespace it parses the same way and the analyzer rejects it (`sema.invalidNamespace`). In a fragment (no header) it's `parse.messageOutsideClass`.

`interface` and `implementation` are special only directly before `{` at the start of an item. The parser takes a section wherever an item may stand; the analyzer says where one is allowed (`sema.nestedSection` for one inside another).

## Generic blocks (docs/bob-proposal-generics.md)
```text
generic     = 'generic' '[' genericParam {',' genericParam} ']' '{' {genericItem} '}'
genericParam = keywordPart ( 'type' | typeName )                # `T: type`, or a value of a stated type: `size: int32`
genericItem = [attributes] ( requires | class | record | enum | genericExtends )
requires    = 'requires' identifier '{' {[attributes] message} '}'
            | 'requires' keywordPart type ( '{' {[attributes] message} '}' | ';' )     # `M: View`: a class, and messages it must have too
genericExtends = 'extends' type ['implements' typeName {',' typeName}] '{' {[attributes] message} '}'
```
- `generic` is special only before `[` at the start of an item, and `requires` only before a name at the start of an item in a generic block. Both are ordinary names everywhere else.
- The nodes are `GenericDecl` (`params`, `items`), `GenericParam` (`valueType` is null for `T: type`) and `RequiresDecl` (`param`, `base`, `messages`; `base` is null without a class). `requires M: View;` parses, and the analyzer rejects it with an empty list (`sema.invalidRequirement`), as it does a `base` that isn't an ordinary class. A repeated parameter name is `parse.duplicateParameter`.
- A `msg` directly in the block is `parse.messageInGeneric`; it stays in `items`. Anything else that isn't listed above is `parse.expected`.
- Only inside a generic block may an `extends` target be a type message: `extends array of: T { … }`.
- What the analyzer builds of this is in semantics.md § Generics.

## Unit messages: the old spellings
The unit's messages used to sit in `extends <unit> { … }`, each marked `@[static]`. Both are migration errors with fix-its, and the tree is built as before (an `ExtendsDecl`, the message without the attribute):
- `extends X { … }` where `X` is the unit's own name (and no `implements`) is `parse.unitExtends`, on the name. The fix-its remove the `extends X {` line and the closing `}` line (only the tokens, if something else shares the line) and move each line between out by the wrapper's indentation (4 spaces when the members are indented 4 more than `extends`), leaving lines inside a multi-line token alone.
- `@[static]` with no value, on a message at unit level or in that wrapper, is `parse.unitMessageStatic`. The fix-it removes it with its comma, or the whole group and the whitespace after it (newlines too, so `msg` moves up to where the group began).
`@[static]` on a class's or another type's messages is unchanged.

## Messages
```text
message     = ['unsafe'] 'msg' pattern ['->' type] ( body | ';' )  # ';' = required (protocol) or abstract (class) message; MessageDecl::unsafe
pattern     = identifier                                          # unary:   msg increment
            | binaryOperator '(' keywordPart type ')'             # binary:  msg + (other: Point)
            | wordOperator '(' keywordPart type ')'               # `and` `or` `xor` `shl` `shr`: only bob's core may (sema.reservedSelector)
            | keywordPart binding { keywordPart binding }         # keyword: msg at: (i: int64) put: (value: int32)
            | identifier ':=' '(' keywordPart type ')'            # setter:  msg count := (n: int64)
binding     = '(' [keywordPart] type ')'                          # (name: Type), or (Type) when the name is the label
body        = '{' { statement | errorSection | contractSection } '}'   # at most one of each section
errorSection = 'error' block [';']                                # block: '{' ['[' blockParam ']'] statementList '}'
contractSection = ('pre' | 'post') '{' ['[' blockParam ']'] { statement | errorSection } '}' [';']
                                                                  # pre: no parameter; post: at most one (the result)
```
- **The result type** follows `->` and is a full `type`, spelled as for a local (`-> array of: string`), up to the body's `{` or the `;`. Brackets after the arrow only group, and a tuple says so: `-> [pointer to: uint8]?`, `-> tuple [int32, string]`, `-> tuple [count: int32, name: string]`. No arrow means no result.
- **The old `[T]` result** (before 2026-11-29) still parses into the same tree, so tools can convert it, but it's `parse.oldResultType`, with the new spelling in the message: `msg size [int32]` → `'-> int32'`, `[[pointer to: uint8]?]` → `'-> [pointer to: uint8]?'`, a tuple is `'-> tuple [int32, string]'`.
- **`pre` and `post` sections** (design §5.6 item 3) are contextual in the same way as `error`: the word followed by `{` at the start of a statement at the body's top level. Each appears at most once (`parse.duplicateSection`). A `pre` with a parameter, or a `post` with more than one, is `parse.sectionParameters`. Nested elsewhere they're `parse.misplacedSection`. They're `ContractSection` nodes (`isPost`; `contractSectionOf(decl, post)`).
- **A guard:** one `error { [e] … }` among a contract section's top-level statements (`guardOf(section)`). A second one is `parse.duplicateSection`.
- `check that: c because: "…"` parses as an ordinary keyword send to `check`. The analyzer gives it its meaning.
- **The `error` section** (design §5.6 item 4) is contextual: `error` followed by `{` at the start of a statement at the body's top level. It may stand anywhere among the statements (by convention last). It has at most one parameter (`parse.sectionParameters`) and appears at most once (`parse.duplicateSection`). Inside a nested block or statement it's `parse.misplacedSection`. Elsewhere `error` is an ordinary name (`error := 1`).
- The parser keeps the section in the body's statement list as an `ErrorSection` node (`errorSectionOf(decl)` finds it), so generic walkers see it.

The selector is every label plus `:` (`toString:isFat:`). Outside the parentheses is always the selector; inside is the parameter, spelled like a local (D7, phase 19). `put: (value: T)` gives label `put`, name `value`; `isFat: (bool)` names the parameter after its label. Duplicate parameter names are an error.

**A setter** (`msg count := (n: int64)`, phase 15) is declared the way it's sent. Its selector is `count:=` and its `MessageDecl` has `messageKind` `setter`. It has exactly one parameter, with no label. Whether it may have a result is the analyzer's rule (`sema.invalidSetter`). A binary or setter parameter must be named (`(other: Point)`); `(Point)` is `parse.expected`.

**The `)` ends the type**, so a parameter's type is a full `type` and a type message needs no brackets: `msg sum: (nums: array of: int32)`. The bracket rule (Types, below) applies inside, as everywhere: `(p: [pointer to: uint8]?)`.

## Parameters: the old spellings
Before phase 19 a parameter was written `name:Type` after its label, with type messages in brackets: `msg at: i:int64 put: value:int32`, `isFat:bool` (compact), `msg + other:Point`, `msg count := n:int64`, `nums:[array of: int32]`. Every old form still parses into the same tree, so tools can convert it, but the message reports one `parse.oldParameter` on its first old parameter, with a fix-it for each: the old text becomes `(name: Type)`, or `(Type)` when the name is the label; a compact part gets a space after the `:`. The type is copied as written, without one pair of grouping brackets (`[array of: int32]` → `array of: int32`; a tuple keeps its brackets). Old and new parts may mix in one message while it's being converted.

## Statements
```text
statementList = { statement }                 # ';' required between statements, optional before '}'
statement   = [attributes] ( 'return' [expression {',' expression}] ';'
                           | 'fail' [expression] ';'                          # design §5.6 item 4
                           | 'defer' ['ifFailed'] block [';']              # DeferStmt, design §5.6 item 4.6
                           | ifStatement | whileStatement | forStatement | loopStatement | caseStatement
                           | ('break' | 'continue') ';'
                           | keywordPart type [':=' expression] ';'         # explicit declaration
                           | 'unsafe' block [';']                          # StatementGroup::unsafe
                           | blockStatement
                           | pattern ':=' expression ';'                    # Destructuring
                           | expression [':=' expression] ';' )             # target: identifier, field access or unary send (setter)
pattern        = '[' patternElement { ',' patternElement } ']'   # names only: [x, y]   [count: c, name: _]
patternElement = [keywordPart] identifier                         # PatternElement; '_' skips
blockStatement = block                        # statement group, when nothing follows on the same line
               | block messageContinuation    # block receiver: `{ … } start;`

ifStatement    = 'if' condition body ['else' (ifStatement | body)] [';']
whileStatement = 'while' condition body [';']
forStatement   = 'for' (identifier [':' typeTerm] | keywordSelector typeTerm | pattern) 'in' condition body [';']
loopStatement  = 'loop' body [';']
caseStatement  = 'case' condition 'of' '{' { caseEntry } '}' ['else' body] [';']
caseEntry      = labels ':' block [';']
labels         = binaryExpr { ',' binaryExpr }
condition      = expression                   # no unparenthesised block literal anywhere inside
body           = '{' statementList '}'        # braces are mandatory: no one-line bodies
```
- **Braces are mandatory** for every control-statement body and every case entry. A missing `{` is `parse.expectedBraces`.
- **Conditions** are ordinary expressions without surrounding parentheses. A block literal in operand position inside a condition is `parse.blockInCondition`, because its `{` would be ambiguous with the body. Parenthesise that part: `if (items anySatisfy: { [e] return e; }) { … }`.
- **`of`** is not reserved (`array of: Part` must keep working). After a `case` subject, the identifier `of` followed by `{` ends the subject instead of being read as a unary send.
- **Case labels** are members, constants, parenthesised ranges, or types when the subject is an object or an `error` section's `[e]`: `Color red, Color green: { … }`, `0: { … }`, `(1 to: 9): { … }`, `ParseError: { … }`. Which are valid is the analyzer's call. The entry body parses as a block literal, so `{ [n] … }` parses; the analyzer accepts a binding only on a payload enum, where `n` is the payload (`sema.invalidCaseBinding` otherwise). The lexer turns `green:` into a keyword token, and inside the entries the parser splits it back into the label and the colon.
- **`fail value;`** takes its value like `return`. A bare `fail;` (P20-03) parses anywhere, with a null `value`; the analyzer allows it only in an `error { }` section, where it passes on the failure being handled (`sema.failValue` elsewhere). The old spelling `fail: value;` is `parse.failColon`. `fail` is reserved, so it can't name a variable or be a selector part (`msg fail: …`).
- **`defer { … }` and `defer ifFailed { [e] … }`** parse into a `DeferStmt` whose `block` is a `BlockLiteral` and whose `onFailure` says whether `ifFailed` was written. `defer` is reserved (phase 18); `ifFailed` is read as part of the statement only right after `defer` and before `{`, so it stays an ordinary name elsewhere. A `defer` without its braced body is `parse.deferBody`. A plain `defer` with a parameter, or a `defer ifFailed` with more than one, is `parse.deferParameters`. The analyzer checks the rest (docs/semantics.md, "defer").
- `self := v;` is an assignment too; only a `@[mutating]` message may use it (semantics.md).
- `x := 4;` is an assignment syntactically. Whether it declares `x` (implicit declaration, design §3.3) is decided in semantic analysis.
- `_ := e;` (P33-01) is an assignment too, with the `Identifier` `_` as its target. The analyzer reads it as working `e` out and letting the value go (semantics.md).
- **Setter sends.** When the target is a unary send, `r count := v;` is the setter send. The parser makes it an `ExpressionStmt` holding a `KeywordSend` with receiver `r`, selector `count:=`, one part range covering `count :=`, and the argument `v`, so `r` is evaluated once. Any other target (`a + b := 3`, `p at: 1 := v`) is `parse.invalidAssignmentTarget`.
- **Group or block?** A `{ … }` at the start of a statement is a block *receiver* only if a message (identifier, keyword, operator) follows **on the same line** as its closing `}`. Otherwise it's a statement group and the next line starts a new statement. That way `@[overflow: wrap] { … }` followed by `x: int32;` on the next line isn't read as a keyword send. (Control statements aren't affected: their bodies are always statement lists.) A statement group with block parameters (`{ [a] … }` with no message after it) is `parse.groupWithParameters`.
- **Patterns.** A statement starting with `[` is a destructuring only when the brackets hold nothing but identifiers, `label:` keywords and commas (at least one token), and `]` is followed by `:=`. Otherwise it's an expression statement. An array or tuple literal before `:=` that isn't a pattern (`[a, 1] := t;`) is `parse.invalidPattern`. `for [k, v] in pairs` takes a pattern in place of the variable; `ForStmt::variable` is empty then and `ForStmt::pattern` holds the `PatternElement`s.
- **Forgotten `;`.** An identifier followed by `:=` at the start of a line is never consumed as a unary selector, so `x := 1` followed by `y := 2;` on the next line reports the missing `;` (`parse.expectedSemicolon`) and continues. On the same line it's a setter's selector (`p count := 5`).

## Expressions
```text
expression  = ['async'] send ['ifFailed' block]                      # AttributedExpr::async; failure clause (D8)
send        = binaryExpr { keywordSelector argument }                # one keyword send; selector = all parts
argument    = ['async'] binaryExpr                                   # jobs add: async self step
binaryExpr  = unaryExpr { binaryOp unaryExpr }                       # precedence table below, left-assoc
unaryExpr   = postfix { identifier }                                 # unary sends bind tightest
postfix     = primary { '.' identifier }                             # field access / qualification
primary     = literal | identifier | 'self' | 'super' | 'nil' | 'true' | 'false'
            | '-' number | '(' expression ')' | '(' type ')' | block | array   # '(' type ')': a type message only, below
            | [attributes] ['unsafe'] '(' expression ')'                    # AttributedExpr (at least one of the two)
            | interpolated | ifExpr | caseExpr
ifExpr      = 'if' expression valueArm 'else' ( ifExpr | valueArm )   # IfExpr (D17); at a statement's start 'if' is the statement
caseExpr    = 'case' expression 'of' '{' { labels ':' caseArm [';'] } '}' [ 'else' valueArm ]   # CaseExpr wrapping a CaseStmt
caseArm     = '{' [ '[' blockParam {',' blockParam} ']' ] ( expression | failStmt ) '}'   # a payload's [n], then one value
valueArm    = '{' ( expression | failStmt ) '}'                     # one expression, no ';'
interpolated = stringHead expression { stringMiddle expression } stringTail   # InterpolatedString: its parts, empty text pieces left out
block       = '{' [ '[' blockParam {',' blockParam} ']' ] statementList '}'
blockParam  = identifier | keywordPart type                           # [i]   [i: int32]   [a, b]   [xs: array of: int32, n]
array       = '[' [expression {',' expression} [',']] ']'
            | '[' keywordPart expression { ',' keywordPart expression } ']'         # TupleLiteral: [count: 3, name: "x"]; no trailing comma
```
- **A type message in parentheses** (P32-01): `(Box of: string) v: "x"`, `(set of: Perm) fromValue: 1`, `(Box of: int32?)`. After `(`, a possibly dotted name followed by `of:`, or `hashtable keys:`, is read twice: as a `type` and as an `expression`, each up to the `)`. There's no lookahead that could decide it, since `(box of: size)` is a message if `box` is a variable or a class with an `of:`.
  - Both fit: a `KeywordSend` with the type in `KeywordSend::type`. The analyzer sets `isType` if the name is a generic type or one of bob's own; until then it's a send.
  - Only the type fits (`int32?`, `block { … }`, `tuple [ … ]`): the same node, with `isType` set by the parser and no arguments.
  - Only the expression fits, or neither: as without this rule.
- **`async`** (design §10.4 decision 2, D8.1) marks a send of an `@[async]` message: `t := async account withdraw: 20;`. It's a contextual word, read as the mark only when an expression follows it (a name, `self`, `super`, `(`, `[`, or a literal), so `async := 1` and `async foo: 2` still use a variable named `async`. The mark covers the whole expression after it, keyword parts included; as a keyword argument it covers that argument. It's an `AttributedExpr` with `async` set and no attributes. To send to the task, parenthesise: `(async self later) wait`. Whether the send needs the mark, and may have it, is the analyzer's rule (`sema.asyncUnmarked`, `sema.asyncMark`).
- **The failure clause** `send ifFailed { [e] … }` (design §5.6 item 4, D8.2) belongs to the whole send in front of it, as `defer ifFailed` belongs to the defer. `ifFailed` followed by `{` ends the expression: a unary chain stops in front of it, and nothing follows the block. It's a `KeywordSend` with `failureHandler` set, selector `ifFailed`, the failing send as receiver and the block as its one argument. `ifFailed` is otherwise an ordinary name. In a condition it's `parse.blockInCondition` like any block; parenthesise the send and its clause.
- **The old handler** `send ifFailed: { … }` (a keyword part followed by `{`) is `parse.oldFailureHandler`, on the `ifFailed:`. It parses into the same clause, and the fix-it drops the colon. So while this migration error exists, a message whose selector has an `ifFailed:` part can't be sent with a block literal in that slot (pass a block variable).
- **`if` expressions** (D17, P19-04a). Anywhere but the start of a statement, `if` begins an `IfExpr`: condition, then-arm, else-arm (another `IfExpr` for `else if`). An arm is one expression, or a `fail` statement, in braces with no `;`. Errors: no `else` (`parse.ifNeedsElse`), an empty arm (`parse.armValue`), statements in an arm (`parse.armStatements`; the parser skips to the arm's `}` and carries on), an unparenthesised `if` in a condition (`parse.blockInCondition`). Used as an operand — either side of a binary operator, the receiver of a unary or keyword send, or before `.field` — it must be parenthesised: `parse.conditionalOperand`, with fix-its inserting `(` and `)`. As a keyword argument or a list element it needs none: `y at: i put: if c { 1 } else { 2 }`.
- **`case` expressions** (D17, P19-04b) follow the same rules: anywhere but the start of a statement, `case` begins a `CaseExpr`. Its one child, `cases`, is a `CaseStmt` with the statement's subject and labels; each entry's body is a `Block` (holding a payload's `[n]`) whose only statement is the arm's value, and `else`, when written, is the else arm's value itself rather than a group. Arm errors and the operand rule are as for `if`. Whether `else` is needed is the analyzer's coverage rule.
- **Tuple literals.** A `label:` right after `[` makes a `TupleLiteral` (labels, their ranges, the elements). Every element then needs a label (`parse.unnamedTupleElement`). An unlabeled `[a, b]` is always an `ArrayLiteral`; the analyzer decides whether it's a tuple (semantics.md § Tuples).
- **Block parameters** are the bracketed list right after the block's `{`, written like a named tuple element (`name: Type`, the type optional). A `[` there starts the parameter list unless it's a destructuring pattern (`{ [a, b] := t; }`). A block whose first statement is an array literal parenthesises it: `{ ([1, 2]) count; }`. `{ [] … }` is `parse.emptyBlockParameters` (a block without parameters has no brackets), and Smalltalk's `{ :a :b | … }` is `parse.oldBlockParameters`.
| Precedence (high → low) | Operators |
|---|---|
| 5 | `*` `/` `%` `shl` `shr` |
| 4 | `+` `-`, and any other operator |
| 3 | `=` `<>` `<` `<=` `>` `>=` |
| 2 | `and` |
| 1 | `or` `xor` |

As in Pascal, `shl` and `shr` bind like multiplication: `1 + x shl 2` is `1 + (x shl 2)`.

A send's range starts at its receiver's first token, its parentheses included: in `(a + b) max: c` the keyword send starts at the `(`. A parenthesised expression has `parenthesized` set.

`?` is only valid as an optional-type suffix. `-` directly before a number in operand position is a negative literal (`a -1` is still subtraction).


## Types
```text
type        = typeTerm [ keywordSelector typeTerm { keywordSelector typeTerm } ]   # type message
typeTerm    = '[' type ']' ['?']                                  # grouping
            | '[' typeList ']'                                      # after a generic's `of:`, an item for each blank
            | 'tuple' '[' typeList ']' ['?']                        # tuple type (contextual word)
            | 'block' '{' [blockParams] ['->' type] '}' ['?']         # block type (contextual word)
            | attributes 'block' '{' [blockParams] ['->' type] '}' ['?']   # attributed block type: @[noalloc] block { uint8 }
            | 'cFunction' '{' [blockParams] ['->' type] '}' ['?']     # C function pointer (contextual word)
            | qualifiedName ['?']                                   # type name
            | qualifiedName identifier {identifier}                 # constant: Day mon
            | number | char | '-' number                            # constant: 0, 'a'
            | constExpr                                             # constant: SIZE - 1, (SIZE + 1) * 2
constExpr   = binaryExpr                                            # with '+', '-', '*', '/' or '%' outermost
typeList    = [ [keywordPart] type { ',' [keywordPart] type } ]   # after `of:` an element may be a constant, 'true' or 'false'
blockParams = [keywordSelector] type { ',' [keywordSelector] type } # labels: all or none
```
- **A tuple type starts with `tuple`** (2026-12-28), wherever one is written: `tuple [int32, string]`, `tuple [count: int32, name: string]`. Bare brackets in a type hold one thing to group, or a generic's list. A bare tuple type is `parse.tupleTypeWord`, with a fix-it; it's still read, so one `bobc --fix` converts a file. `tuple [int32]`, one part without a name, is `parse.tupleTypeParts`. `tuple` is only special directly before `[` in a type position. The node is a `TupleType`. Parentheses aren't allowed in types, only in a calculated constant.
- **Brackets in types (the one bracket rule, D7).** Grouping brackets are for a type message that is another type message's argument (`array of: [Task of: int32]`, `by: [0 to: 3]`) or that comes before `?` (`[array of: int32]?`), and nowhere else. Anywhere else, grouping a type name, an optional, a block type or a type message is `parse.typeBrackets`, with fix-its that remove both brackets and the spaces just inside them: `[Point]?` → `Point?`, `x: [array of: int32]` → `x: array of: int32`, `cFunction { [pointer to: uint64] }` → `cFunction { pointer to: uint64 }`. Tuples aren't grouping and are left alone. The old `block { [T] }` result form is reported as that, not as this. Inside an old-form parameter (`nums:[array of: int32]`) the brackets were needed, so only `parse.oldParameter` is reported; once it's converted, a redundant pair inside shows up on the next run.
- **A block type is `block` and braces** (the word since 2026-12-28): the parameter types, comma-separated, then optionally `->` and the result type: `block { int32, int32 -> bool }`, `block { int32 }`, `block { -> int32 }`, `block { }`. Each part is a full `type`, so `block { array of: int32 -> set of: Perm }` and `block { [pointer to: uint8]?, int32 -> bool }` work. It's a `BlockType` node. Without the word it's `parse.blockTypeWord`, with a fix-it, and still read. `block` alone is a type name (a parameter's inferred shape), and is only special directly before `{` in a type position. There, `{` followed by `return` still opens a message's body (`msg f -> block { return …`), so that the error is about the bare `block`; in `extends block {` it always does.
- The old bracketed result (`block { int32 [bool] }`, `block { [int32] }`) is `parse.oldResultType` with the new spelling, and parses into the same node. A lone bracketed entry without `?` (`block { [T] }`) is read as the old result, since as a parameter its brackets would be redundant.
- Attributes may come before a block type in any type position: `(f: @[noalloc] block { uint8 })`, `type H := @[noalloc] block { uint8 };`, `@[noalloc] block { }?`. They go in `BlockType::attributes`. Anything other than `block {` after the attributes is `parse.expected` (`a block type after the attributes, as in '@[noalloc] block { uint8 }'`). Which attributes are allowed is the analyzer's call (semantics.md § `@[noalloc]`).
- **Labelled parameters (D18, phase 19).** Each parameter of a block type may carry a label: `block { width: int32, height: int32 -> int32 }`. The label is a keyword part directly before the type, as in a tuple type, but without brackets: brackets stay a tuple, so `block { tuple [x: int32, y: int32] -> int32 }` is a block taking one tuple. Labels go in `BlockType::labels` (and `labelRanges`), and the node gets a `labels` property (comma-joined); `params` holds only the types. Either every parameter is labelled or none: a mix is `parse.blockTypeLabels`, and the labels are dropped. Whether a label is allowed (not `run`, not repeated, not on a `cFunction`) is the analyzer's call.
- `cFunction { int32 -> int32 }` is a block type with `cFunction` in front: a `BlockType` node with the `cFunction` property set. `cFunction` is only special directly before `{` in a type position.
- A message declared with `@[extern: "C"]` may end with `;` instead of a body (a C import). The parser accepts `;` on any message; the analyzer decides where it's allowed.
- Type messages: `array of: Part`, `array of: uint8 by: [0 to: 511]`, `hashtable keys: K values: V`, `set of: Perm`, `pointer to: uint32`, `volatilePointer to: Regs`, `slice of: uint8`, `port of: uint8`, `Task of: int64`, `Task of: Config fails: ConfigError` and `Task fails: E`, subranges `0 to: 100` and `Day mon to: Day fri`. The parser reads them all the same way; the analyzer tells `pointer to: T` and `volatilePointer to: T` apart from a subrange by the receiver name. A nullable pointer is the optional `[pointer to: T]?`.
- **What `of:` fills in.** One type (`Vector of: Date`), a list in order (`RingBuffer of: [Packet, 64]`) or a named list (`Cache of: [Key: string, Value: int32]`). A list is a `TupleType`, and its elements may be constants: a number, a character, `Color red`, `true` or `false`. A constant's name (`SIZE`) reads as a `TypeName`. The parser marks such a list (`TupleType::isList`) after the `of:` of anything but bob's own types (`array`, `Task`, …), where bare brackets are a tuple without its word; the analyzer rejects one where the receiver isn't generic (`sema.expectedType`). Lists inside the list, and after other keywords, hold only types.
- **Calculated constants.** A constant in a type may be followed by `+`, `-`, `*`, `/` or `%` and more operands: `[0 to: SIZE - 1]`, `RingBuffer of: [Packet, SIZE * 2]`. It's an ordinary `BinarySend`, with the names in it as `Identifier`s; a name alone is still a `TypeName`. A `(` starts one only if such an operator is inside the parentheses, so `array of: (int32)` is still `parse.expected`. The parser takes any operand; the analyzer says which are constants (`sema.invalidTypeConstant`).
- A bare constant (`x: 5;`, `x: SIZE + 1;`) is `parse.expectedType`.

## Attributes
```text
attributes  = '@[' [attribute {',' attribute}] ']' { '@[' … ']' }
attribute   = name {'.' name} [':' binaryExpr]                       # static, align: 16, reflect.requires: invoke
```
Attributes attach to the unit, items, class members, fields, statements (including groups), and parenthesised expressions.

## `unsafe`
`unsafe` is a contextual keyword (design §6.4 item 6, D5): only directly before `msg`, `{` (at the start of a statement) or `(` in an expression, after any attributes (`@[noalloc] unsafe msg`, `@[overflow: wrap] unsafe (a + b)`). Anywhere else it's an ordinary identifier, so a variable, selector or unit may be called `unsafe`. It sets `unsafe` on the `MessageDecl`, `StatementGroup` or `AttributedExpr` (an `AttributedExpr` may have no attributes). `unsafe { … }` followed by a message on the same line is `parse.unsafeBlockValue`: it's a statement, not a block value.

The old attribute `@[unsafe]` (with no value) is `parse.unsafeAttribute`. The parser drops it from the attribute list, sets the flag as the keyword would, and attaches fix-its: a lone `@[unsafe]` directly before the construct becomes `unsafe`; otherwise `unsafe` (with its comma, or the whole `@[unsafe]` group and the spaces after it) is removed and `unsafe ` inserted before `msg`, `{` or `(`. Before anything else there's no fix-it.

## Limits
- Nesting (parentheses, blocks, brackets, nested types, nested statements, namespaces, `else if` chains) goes 256 levels deep. Each shape counts towards the same 256.
- An expression can be 1000 operations high. `a + b + c` is two: each operator holds what's to its left. Sends in a row (`a b c`) count the same way.
- Past a limit the parser reports `parse.tooDeep` once per file, puts an `Error` node there, skips to the matching close and goes on. Lists (statements, elements, arguments, declarations) have no limit.

## Error recovery
Every list (items, class/record/extends members, fields, enum members, statements, case entries) recovers independently. On a syntax error the parser reports one diagnostic, skips to the next `;` or the end of a balanced `{ … }` at the same level, and records an `Error` node covering the skipped text. The rest of the file is still parsed and the tree is always complete.
