# bob — proposal: threads without a `Thread` class

> **Status 2026-12-27 (`89dc276`).** Phase 26 built the first half, in a slightly different shape. bob's `docs/semantics.md` is the record.
> - **Built:** thread options (§3), as `startOnNewThread: (ThreadOptions name: … priority: …)` and `group start: { … } onNewThread: options`; `@[threadLocal]` for hosted programs (§5); `Thread current` and `ThreadId` (§6); native handles, borrowed and owned (§7).
> - **Phase 30:** attaching foreign threads (§8) is built (P30-02), automatic rather than with `Thread attachCurrent:`. Executors (§4) are half built (P30-01): `@[executor] ui;`, `ui run: { … }` and `@[runsOn: ui]` messages, with a `wakeWith:` block instead of an `Executor` protocol; `@[runsOn:]` classes are next. `@[threadLocal]` in freestanding programs (§5) is postponed.
> - **Not scheduled:** the `Threads` capability, kernel primitives (§9).

Status: draft for discussion, 2026-12-10. This comes from a design conversation, not from reading the current tree, so names of runtime files and existing messages need checking against `main`. Everything here is **[Proposed]** unless marked **[Open]**. The syntax is a suggestion to show shape. It isn't final.

## 1. Summary

bob has no native thread type, and it shouldn't get a general one. Tasks, groups, pools, `@[async]`, `@[shareable]` turns, atomics, mutexes and semaphores cover most concurrent code, and they're safer than raw threads. Several planned features rely on the runtime owning every scheduling point: deterministic record and replay (classes-and-core-types §6.3), the effect analyses, and `--explain-*`.

Some real jobs do need a particular OS thread, though, and bob can't express them today. Without a supported way in, people will call `CreateThread` or `pthread_create` through the C interface. No analysis can see that code, and that's the actual long-term risk.

This proposal adds narrow, checked escape hatches instead of a `Thread` class:

| § | Feature | Solves |
|---|---|---|
| 3 | Dedicated tasks with thread options | blocking calls, priority, affinity, stack size, names |
| 4 | Executors and `@[runsOn:]` | thread affinity (UI threads, STA COM, GL contexts) |
| 5 | `@[threadLocal]` storage | per-thread state; per-CPU data in the kernel |
| 6 | `Thread current` (identity only) | assertions, logging, diagnostics |
| 7 | Native handles (borrowed and owned) | handing the thread to another API |
| 8 | Attaching foreign threads | C callbacks on threads bob didn't create |
| 9 | Kernel primitives (separate) | bob implementing threads, not using them |

Everything in §3–§8 needs the `Threads` capability (classes-and-core-types §6.1).

## 2. Where the current model falls short

1. **Thread affinity.** Some OS objects belong to the thread that created them:
   - an HWND and its message loop;
   - STA COM objects (relevant now that bob does COM, P12-19);
   - OpenGL contexts;
   - some audio and driver callbacks.

   A pool task can run on any worker, so there's no correct way to write this code.
2. **Blocking calls.** A task that makes a long blocking C or OS call holds a pool worker. Enough of them starve the pool.
3. **Real-time and placement control.** Audio, render and per-core worker threads need priority, core affinity (and NUMA placement), stack size, and a name for debuggers and profilers.
4. **Thread-local state.** Per-thread arenas, logging context, and capturing `errno`/`GetLastError` right after a C call. The freestanding loader rejects PE TLS today (kernel-DLLs review).
5. **Foreign threads.** A C library may call a bob callback on its own thread. Nothing says how that thread joins the runtime, or how ARC and `@[shareable]` turns behave on it.
6. **Kernels.** In a bob kernel, bob *implements* threads. That needs different primitives (§9) and must not get merged into the hosted design.

Swift took the same route (tasks first, no thread type) and later had to add `@MainActor`, task-locals, custom actor executors and task executor preference for these exact problems. It's better to plan for them now.

## 3. Dedicated tasks

A dedicated task runs on a new OS thread that it owns for its whole life. It's still a task: it belongs to a group, the group waits for it, it can fail, and the runtime records when it starts and ends.

```
Tasks run: { [group]
    audio := group startDedicated: { self renderLoop; }
                          options: (ThreadOptions name: "audio"
                                                priority: ThreadPriority realtime
                                                stackSize: 256 * 1024);
    ...
}
```

`ThreadOptions` fields (all optional):

| Field | Meaning | Notes |
|---|---|---|
| `name:` | debugger/profiler name | `SetThreadDescription`, `pthread_setname_np` |
| `stackSize:` | bytes | rounded to the page size |
| `priority:` | `ThreadPriority` enum | portable levels, mapped per platform |
| `affinity:` | set of logical CPUs | **[Open]** NUMA node as a separate field? |
| `apartment:` | `ComApartment sta` / `mta` / `none` | Win32 only. The runtime calls `CoInitializeEx` on entry and `CoUninitialize` on exit |

Rules:
- A dedicated task never runs pool work, and pool tasks never run on it.
- Blocking inside it is fine. That's the point.
- The same `startDedicated:` exists on `pool`s for a "pool of dedicated threads" **[Open]**, but that may be scope creep.
- Priority and affinity of a *running* dedicated task can be changed through bob messages (`t priority: …`, `t affinity: …`), so the raw handle (§7) isn't needed for common cases.

## 4. Executors and `@[runsOn:]`

An executor is anything that can run task turns. It's a protocol, so a Win32 message loop, a GLFW loop or a kernel scheduler can host bob tasks:

```
protocol Executor {
    msg enqueue: job:Job;
    msg isCurrent -> bool;
}
```

Built-ins: the default pool, a dedicated task's thread (a dedicated task can serve as an executor once it enters `self runExecutor`), and the main thread for hosted programs.

Classes and messages can be tied to an executor:

```
@[runsOn: ui]
class MainWindow { ... }
```

- A send from code that isn't known to be on `ui` must be `@[async]`, which hops to the executor. The analyzer enforces this the way it enforces `@[shareable]`.
- `--explain-effects` reports *why* a send hops ("`MainWindow` is `@[runsOn: ui]`; caller runs on the pool").
- Executor names are declared once (`@[executor] ui := …`) so the check is by identity, not by string.
- **[Open]** Whether `@[shareable]` turns can be given a preferred executor, so an actor's turns always run on one thread.

## 5. `@[threadLocal]`

```
@[threadLocal] scratch: Arena;
@[threadLocal] lastOsError: uint32;
```

- Allowed on module-level variables and class-side state, not on instance fields.
- Hosted: lowered to native TLS (`thread_local` in LLVM).
- Freestanding/kernel: lowered to per-CPU data through the segment base (GS on x86-64), set up by the kernel's CPU bring-up. The same attribute, a different storage class.
- The freestanding PE loader needs either TLS support or a rule that DLLs can't declare `@[threadLocal]` **[Open]**.
- On pool tasks, a value isn't kept across a suspension point (the task may resume on another worker). The analyzer warns when a `@[threadLocal]` read and a later write in one message are split by an `await`. **[Open]** Add task-locals (values that follow the task) as a separate feature.

## 6. `Thread current`

`Thread current` returns a `ThreadId`: a value you can compare, hash and print. It can't start, stop or change anything.

```
check that: Thread current = uiThread;
```

## 7. Native handles

Needed when another API wants the thread itself. All of this is `@[unsafe]` and needs the `Threads` capability.

### 7.1 Types
`NativeThreadHandle` and `NativeThreadId` are opaque per-platform types:

| Platform | Handle | Id |
|---|---|---|
| Win32 | `HANDLE` | `DWORD` (`GetThreadId`) |
| POSIX | `pthread_t` | `pid_t` (`gettid`) |
| bob kernel | the kernel's own thread reference | its thread number |

They go straight into C calls. Code that assumes Win32 won't compile on POSIX by accident.

### 7.2 Borrowed (the default)
```
h := t nativeHandle;                 # dedicated task
h := Thread current nativeHandle;    # current thread
```
- Valid only while the thread is alive. Treated like a borrowed field read: it can't be stored in a field or captured by an escaping block **[Open]** (needs the borrowed-value rules from the `@[noalloc]` proposal).
- On Win32 the runtime gives the real handle it got from `CreateThread`, never the `GetCurrentThread` pseudo handle. The pseudo handle always means "the calling thread", so it's wrong to pass to another thread.

### 7.3 Owned
```
owned := t duplicateNativeHandle;    # class NativeThread, closes in deinit
```
- Win32: either `DuplicateHandle(GetCurrentProcess(), src, GetCurrentProcess(), &out, 0, FALSE, DUPLICATE_SAME_ACCESS)`, or `OpenThread(access, FALSE, id)` with explicit access rights. Both give a real handle that must be closed with `CloseHandle`. Duplicating the pseudo handle is also the documented way for a thread to get a real handle to itself.
- POSIX: `pthread_t` has no reference count. The owned wrapper keeps the thread from being detached or joined while it lives. **[Open]** Whether POSIX needs an owned form at all.
- Use it when the other API keeps the handle, or when the handle must outlive the task. It fits the owned-handle-with-`deinit` direction from the errors-and-resources review.

### 7.4 Pool threads
A pool task can move to another worker at every suspension point. So `Thread current nativeHandle` inside a pool task is meaningful only until the next suspension. Two options:
- **A (strict):** `nativeHandle` only on dedicated tasks and attached threads. `Thread current nativeHandle` is a compile error in code that might run on the pool.
- **B (warn):** allowed everywhere, and the analyzer warns when the value is used across a suspension point.

Recommendation: **A**, with `--allow-pool-native-handle` for experiments.

### 7.5 What the raw handle can break
Document as undefined behaviour:
- `SuspendThread`, `TerminateThread`, `pthread_cancel`, `pthread_kill`;
- changing priority or affinity of a pool worker;
- `CloseHandle` on a borrowed handle.

The bob-level messages in §3 cover the legitimate needs, so the raw handle should only be needed for truly foreign APIs:
- `AvSetMmThreadCharacteristics` (MMCSS);
- `QueueUserAPC`;
- debuggers, profilers and ETW;
- `SetThreadDescription` on older SDKs.

### 7.6 Record and replay
Anything done through the raw handle is invisible to §6.3's recorder. A debug build logs every `nativeHandle` and `duplicateNativeHandle` call. A replay that diverges can then point at them as the likely cause.

## 8. Attaching foreign threads

```
Thread attachCurrent: { ... bob code ... }
```

- Registers the calling OS thread with the runtime for the block's length, runs the block, then detaches.
- While attached, the thread has a `ThreadId`, `@[threadLocal]` works, `nativeHandle` is available (borrowed, and it points at a thread bob didn't create), and sends to `@[shareable]` objects queue as normal turns.
- Generated C-callable entry points (`@[export]`) could attach automatically. **[Open]** Is the cost acceptable on every call, or is it opt-in with `@[export: attach]`?
- ARC is already atomic for shared objects. Attaching adds no new rule there, but **[Open]** the non-atomic single-core refcount idea (noalloc proposal §1.9) must turn off when any foreign thread can attach.

## 9. Kernel primitives (separate track)

In the freestanding profile, bob is the scheduler. It needs:
- a `Stack` (allocated pages plus a guard page);
- a saved `CpuContext` record (`@[packed]`, layout checked with `meta size`);
- `Cpu switchFrom: a to: b`, an `@[unsafe]` intrinsic;
- per-CPU data, which is §5's `@[threadLocal]` lowering.

A kernel's own `Thread` class is then ordinary bob code built on these, and it can act as an `Executor` (§4) so hosted-style tasks run on it. This belongs in its own proposal. It's listed here so the two designs don't get merged.

## 10. Build order

1. `Thread current` and `ThreadId` (§6). Small, and useful for tests right away.
2. Dedicated tasks with `name:` and `stackSize:` (§3), then `priority:`, `affinity:`, `apartment:`.
3. Borrowed native handles on dedicated tasks (§7.2), then owned handles (§7.3).
4. `@[threadLocal]` hosted (§5).
5. Executors and `@[runsOn:]` (§4). The largest piece; it touches the analyzer.
6. Attaching foreign threads (§8).
7. Kernel primitives (§9), as a separate proposal.

## 11. Tests

- Dedicated task with a blocking `Sleep`/`nanosleep` while the pool finishes other work (no starvation).
- A dedicated task's name and stack size, checked through the native API.
- An STA dedicated task that creates and uses an apartment-threaded COM object.
- `@[runsOn: ui]`: negative tests for a synchronous send from the pool; a positive test that hops and runs on the right `ThreadId`.
- `duplicateNativeHandle`: the handle stays valid after the task ends; leak check confirms `CloseHandle` runs.
- `@[threadLocal]`: two dedicated tasks see separate values; the warning fires across a suspension point.
- Attach: a C library thread calls an exported bob message that sends to a `@[shareable]` object.

## 12. Open questions (collected)

- NUMA placement in `ThreadOptions`.
- Pools of dedicated threads.
- Preferred executors for `@[shareable]` turns.
- TLS in the freestanding PE loader, or no `@[threadLocal]` in DLLs.
- Task-locals as a separate feature.
- Storage rules for borrowed handles.
- Whether POSIX needs an owned handle.
- Automatic or opt-in attach for exported entry points.
- Non-atomic refcounts versus attachable foreign threads.

## Sources
- Microsoft Learn, [GetCurrentThread](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-getcurrentthread): the pseudo handle, and duplicating it to get a real handle.
- Microsoft Learn, [Thread Handles and Identifiers](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-handles-and-identifiers).
- Raymond Chen, [The GetCurrentThread function is like a check payable to Bearer](https://devblogs.microsoft.com/oldnewthing/20141015-00/?p=43843).
