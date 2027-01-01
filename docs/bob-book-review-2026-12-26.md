# Review: The Book of Bob (`docs/bob.md`)

First written 2026-12-26 against `4678a92`. **Redone 2026-12-27 against `main` at `89dc276`.** Every example that stands alone (34) was run through bob's analyzer and **all of them pass**. I supplied the missing context for the main fragments, the new ones on `case` over classes, thread options and `@[threadLocal]` included. Fragments that need a lot of outside context (COM, ports, DLLs) were read, not run. Nothing was executed.

> **Applied 2026-12-27 (`07908ec`).** Every correction below is in the book, merged with P27-03's changes, and `bob-book.patch` is finished with. Rechecked there: the stand-alone examples still pass, and the trap and code lists match the source. One name is missing from Appendix C's list of attributes the compiler writes into interface files: `abstract`.

> **2026-12-28.** `block { … }` types have landed and the book uses them ("Still worth doing", item 3). `abstract` is in Appendix C. Item 1, testing the book's examples and lists, is still open.

> **2027-01-01.** Item 1 is built in part, since 2026-12-29 (`a5e7afd`): `tests/docTests.cpp` compiles or parses the book's examples, and checks that every diagnostic code in `src/` is explained and that none is explained that's gone. It doesn't compare Appendix B's traps with `trap.cpp`, nor Appendix C with the compiler's list of attributes.

## Verdict
The book is in good shape. Each phase updates its own section, so phases 25–27 are already in it. What goes stale is the text around them: the generics answer, the reference lists and the "not built" appendix.

The corrections below are in **`bob-book.patch`** (handed over in the chat), made for `89dc276`. It replaces `bob-book-2026-12-26.patch`, which no longer applies.

## Corrections in the patch
| Part | Was | Now |
|---|---|---|
| 8, the Provisional note | Class values "decided but not built"; `@[final]` proposed | Both removed: class values are built, and `@[final]` was dropped (D12). Abstract messages added |
| 8, Does bob have generics? | "No, by decision", with type-returning messages planned | "Not yet": the `generic [T: type] { … }` block, being built, compile-time only |
| 9, stack or heap | — | An object built through `self` or a class value goes on the heap when the class has subclasses |
| 16, debugger | "Strings, dictionaries and optionals still show as raw structs" | They show as values; bob expressions aren't evaluated |
| 16, traps | Put a breakpoint on `bobRuntimeTrap` | The same, with `-g`, and its caller is the line that trapped |
| 16, libraries | `bobTooling` without references and rename | Added |
| B, codes | "About 200"; no `supports:` codes | "More than 250"; three `supports:` codes added |
| B, traps | Four missing: the `utf16Into:` buffer, a thread that can't start, no native handle, a `@[threadLocal]` that needs itself | Added. `incr`/`decr` on enums and bad `ThreadOptions` values are mentioned too |
| C, attributes | No `threadLocal` row; three interface-only names missing | Added |
| D, Smalltalk | Class-side messages are `@[static]` | Also inherited, and a class is a value |
| G, not built | "As of 2026-12-24, after phase 20"; lists `@[final]` | Date, generics, `block { … }` types, abstract messages, debugger limits |

**Dropped since the first version,** because `main` now covers them: telling error subclasses apart (P25-02, P25-03), and what a `defer` can assume about a checked variable (P25-04).

## Still worth doing (not in the patch)
1. **Test the book's examples and lists.** `bobToolingTests` can pull the code blocks out of `bob.md` and analyze the complete ones, with no LLVM. The same test can compare Appendix B's traps with `trap.cpp`, and Appendix C with the attribute list in `lint.cpp`. Both fell behind again within a day.
2. **Names in examples.** Several use `p` as a variable. In a program called `p`, that's an error, because the program's name is a type. A reader who pastes into `p.bob` gets a puzzling message.
3. **When `block { … }` types land,** Parts 5, 7, 8 and 15 and Appendix A change. `bobc --fix` won't reach code inside Markdown.
