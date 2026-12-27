# Review: The Book of Bob (`docs/bob.md`), 2026-12-26

Checked against `main` at `4678a92`. Every example that stands alone (about 30) was run through bob's analyzer and **all of them pass**. I supplied the missing context for the main fragments in Parts 4, 7, 8, 10 and 13, and those pass too. Fragments that need a lot of outside context (COM, ports, DLLs, some task examples) were read, not run. Nothing was executed.

## Verdict
The book is in good shape. It was updated with each phase, so phases 23–25 are already in it. What's stale is mostly the sentences around them. The benchmark table matches the latest figures in `benchmarks.md`.

The corrections below are in `bob-book-2026-12-26.patch` (handed over in the chat): 19 lines added, 16 removed.

## Corrections in the patch
| Part | Was | Now |
|---|---|---|
| 6, What should a message fail with? | Handlers can't tell error subclasses apart | `if e supports: TimeoutError { … }` can; `case` still can't |
| 8, the Provisional note | Class values "decided but not built" | Removed: they're built. `case` over classes added as planned |
| 8, Does bob have generics? | "No, by decision", with type-returning messages planned | "Not yet": the `generic [T: type] { … }` block, compile-time only |
| 9, stack or heap | — | An object built through `self` or a class value goes on the heap when the class has subclasses |
| 16, debugger | "Strings, dictionaries and optionals still show as raw structs" | They show as values; bob expressions aren't evaluated |
| 16, traps | Put a breakpoint on `bobRuntimeTrap` | The same, with `-g`, and its caller is the line that trapped |
| 16, libraries | `bobTooling` without references and rename | Added |
| B, codes | "About 200"; no `supports:` codes | "More than 250"; three `supports:` codes added |
| B, traps | `utf16Into:`'s trap missing; `incr`/`decr` on enums not mentioned | Added |
| C, interface-only attributes | — | `unbuildable`, `subclassed`, `unsendable` |
| D, Smalltalk | Class-side messages are `@[static]` | Also inherited, and a class is a value |
| G, not built | "As of 2026-12-24, after phase 20" | Date, generics, `block { … }` types, `case` over classes, debugger limits |

## Still worth doing (not in the patch)
1. **Test the book's examples.** The 2026-12-09 review suggested it. It's now cheap: `bobToolingTests` can pull the code blocks out of `bob.md` and analyze the complete ones, with no LLVM. A short marker for "this is a fragment" would cover the rest.
2. **Overloaded names in examples.** Several use `p` as a variable. In a program called `p`, that's an error, because the program's name is a type. Harmless in the book, but a reader who pastes into `p.bob` gets a puzzling message.
3. **`defer` and checked variables.** After the `defer` fix (see the progress review), add a sentence to Part 9: a `defer` can rely on a nil check only if nothing assigns the variable later in the scope.
4. **When `block { … }` types land,** Parts 5, 7, 8 and 15 and Appendix A change. `bobc --fix` won't reach code inside Markdown.

## From the 2026-12-09 review
The topics it asked for now have sections: the safety model, debugging, cleanup, numbers, equality, operators, iteration, vectors, COM, DLL versions, the program's environment, and a tour. The contents follow its suggested order.
