#pragma once

#include <cstdint>

struct BobClass;
struct BobClassLink;
struct BobElementType;
struct BobThreadLocal;
struct BobString;
struct BobStr;

extern "C" {

// The program's `main:`; `args` is an `array of: string` (borrowed).
int32_t bobMain(void* args);

void bobStart();

void bobRuntimeWrite(int32_t stream, const uint8_t* bytes, uint64_t count);

[[noreturn]] void bobRuntimeTrap(int32_t reason);
// What each abi::TrapReason says, by its number. Debuggers read these two by name (docs/debugging.md).
extern const char* const bobTrapReasonText[];
extern const int32_t bobTrapReasonCount;
// A failed plain contract check (design §5.6 item 3); `part` is an abi::ContractPart.
[[noreturn]] void bobContractFailed(int32_t part, const char* message, const char* text, const char* file, int32_t line, int32_t column);

void* bobAllocObject(BobClass* cls);
void bobRetain(void* object);
void bobRelease(void* object);
// Weak and unowned references count separately: they keep a destroyed object's
// memory (not its fields) until the last of them is gone.
void bobWeakRetain(void* object);
void bobWeakRelease(void* object);
// The object behind a weak reference, retained (+1), or null once it's destroyed.
void* bobWeakLoad(void* object);
// The same for an unowned reference, which traps once the object is destroyed.
void* bobUnownedLoad(void* object);
// Whether the object lives in a stack frame (placed there by escape analysis).
bool bobObjectIsOnStack(void* object);
void* bobMsgSendLookup(BobClass* cls, const char* selector);
// The witness table of `cls` for `protocol` (a BobProtocol). Reads only
// immutable data; a class that doesn't conform traps (well-typed code can't).
void* const* bobWitness(const BobClass* cls, const void* protocol);
// Whether `cls` conforms to `protocol`: `obj supports: Barker`.
bool bobClassConforms(const BobClass* cls, const void* protocol);
// Reflection (design §9): `c isKindOf: d` (superclass chain) and `c respondsTo: "sel"`.
bool bobClassIsKindOf(const BobClass* cls, const BobClass* other);
// `c = d` when the pointers differ: copies of one static module's class in two images
// that share the runtime match by BobClass::identity.
bool bobClassSame(const BobClass* cls, const BobClass* other);
bool bobClassRespondsTo(const BobClass* cls, const BobStr* selector);
// Introspection (design §9): owned arrays built from the classes' BobClassMeta,
// superclass first. `metaClass` is the program's FieldMeta or MessageMeta class,
// `metaElement` its element descriptor and `stringElement` that of a string.
void* bobClassFields(const BobClass* cls, BobClass* metaClass, const BobElementType* metaElement);
void* bobClassMessages(const BobClass* cls, BobClass* metaClass, const BobElementType* metaElement, const BobElementType* stringElement);
void* bobClassProtocols(const BobClass* cls, const BobElementType* stringElement);
// `c get: "name" of: object` (write = 0) and `c set: … to:` (write = 1): the
// offset of the public, strongly held field `name` of type `typeKey`. Traps
// unless `object` is a `cls` and the field exists with that type; writing also
// needs its class at `invoke`.
uint64_t bobClassFieldOffset(const BobClass* cls, const void* object, const BobStr* name, const BobString* typeKey, uint32_t write);
// `c perform: "sel" on: object …`: the implementation (a `.msgSend` thunk,
// called as (self, selector, args…)) that `object`'s class has for `selector`
// with exactly `signatureKey`. Traps otherwise.
void* bobClassMethod(const BobClass* cls, const void* object, const BobStr* selector, const BobString* signatureKey);
// `c new`: a new default-constructed object (owned), which must be an
// `expectedClass` (or conform to `expectedProtocol` when that isn't null).
void* bobClassNew(const BobClass* cls, const BobClass* expectedClass, const void* expectedProtocol);
// `Class named: "unit.Button"` or `"Button"`: the class at `invoke` with that
// qualified name, else the only one with that bare name, else null.
const BobClass* bobClassNamed(const BobStr* name);
// Sets the superclasses, and what's inherited from them, of classes that inherit from another
// DLL; an image does this before it registers its classes.
void bobLinkClasses(const BobClassLink* first, const BobClassLink* last);
// An image sharing this runtime (a program or bob DLL, design §6.9) lists its classes:
// [first, last) of its class registry section; `image` is its module handle.
void bobRegisterClasses(const BobClass* const* first, const BobClass* const* last, const void* image);
// `Library load: path`: the DLL's image handle, or null with `error` (an IoError) set.
void* bobLibraryLoad(const BobStr* path, int32_t* error);
// `Library loadImage: bytes` (freestanding runtime only): maps the DLL file in `bytes`
// into pages from the Platform hooks, resolves its imports from this runtime and from
// DLLs loaded before it, and runs its entry. The image handle, or null with `error` set.
void* bobLibraryLoadImage(const uint8_t* bytes, uint64_t count, int32_t* error);
// `library classesImplementing: P`: an array of the image's invoke-level classes that
// conform to the protocol.
void* bobImageClassesImplementing(const void* image, const void* protocol);
void bob_msgSend();
void bobRuntimeReportLeaks();

// Runtime-owned buffers (strings, arrays, tables): counted in the leak report.
void* bobAllocBuffer(BobClass* cls, uint64_t size);
void* bobGrowBuffer(void* buffer, uint64_t size);

// Console, File, Clock (design §10.3). `error` receives an abi::IoError code, 0 on success.
void bobConsoleWrite(int32_t stream, const BobStr* text, int32_t newline);
void bobConsoleReadLine(int32_t* ok, BobStr* out);
int64_t bobFileOpen(const BobStr* path, int32_t mode, int32_t* error);
void bobFileClose(int64_t handle);
int64_t bobFileRead(int64_t handle, uint8_t* bytes, uint64_t count, int32_t* error);
void bobFileWrite(int64_t handle, const uint8_t* bytes, uint64_t count, int32_t* error);
void bobFileSeek(int64_t handle, int64_t offset, int32_t* error);
int64_t bobFileSize(int64_t handle, int32_t* error);
// The whole file: checked UTF-8 into `out`, or an `array of: uint8`. Empty on failure.
void bobFileReadText(const BobStr* path, int32_t* error, BobStr* out);
void* bobFileReadBytes(const BobStr* path, int32_t* error);
void bobFileWriteAll(const BobStr* path, const uint8_t* bytes, uint64_t count, int32_t* error);
int64_t bobClockNanoseconds();
int64_t bobClockWallNanoseconds();

// `Thread current`: the calling thread's number, never 0 and never another thread's, not
// even one's that has ended. Threads bob didn't start have one too.
uint64_t bobThreadCurrent();

// The calling thread is the program's main one: before any bob code runs.
void bobThreadMain();
// First in every function that C calls (exports, C function blocks): a thread that bob didn't start
// gets its own heap, @[threadLocal] values and failure trace, until it ends.
void bobThreadEnter();

// Where the calling thread's value of a `@[threadLocal]` variable is, made if it has none; it
// stays there until released. Release: all of the thread's. Forget: without releasing them,
// when the code that made them stopped halfway (compile-time code).
void* bobThreadLocalValue(BobThreadLocal* variable);
void bobThreadLocalsRelease();
void bobThreadLocalsForget();

// `t nativeHandle` and `Thread current nativeHandle`: handles the runtime closes, with the task
// and at the thread's end. Duplicate makes one a `NativeThread` owns; Check traps on its 0.
uint64_t bobTaskNativeHandle(void* task);
uint64_t bobThreadNativeHandle();
uint64_t bobNativeHandleDuplicate(uint64_t handle);
uint64_t bobNativeHandleCheck(uint64_t handle);
void bobNativeHandleClose(uint64_t handle);

// Error-return traces (design §5.6 item 4): `site` is a TraceStep constant. Fail starts
// a new trace, step adds to it; `Console trace` reads it, `Console writeTrace` prints it.
void bobTraceFail(const void* site);
void bobTraceStep(const void* site);
uint32_t bobTraceCount();
const void* bobTraceAt(uint32_t index);
void bobTraceWrite(int32_t enabled);

// Tasks (design §10.4). Results are owned; the block value is borrowed.
void* bobTaskStart(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType);
// `startOnNewThread`: the same, on a thread of its own instead of the default pool.
void* bobTaskStartThread(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType);
// The same with the fields of a `ThreadOptions`; `priority` and `apartment` are enum values or
// abi::threadOptionUnset. Bad ones trap.
void* bobTaskStartThreadWith(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType,
                             const BobStr* name, int64_t stackSize, int32_t priority, const int64_t* processors, uint64_t processorCount,
                             int32_t apartment);
bool bobTaskWait(void* task, int64_t timeoutNanoseconds);
bool bobTaskIsDone(void* task);
// `TaskPool threads: n` (owned; traps unless 1 ≤ n ≤ 65535) and `pool start: { … }`
// (a null pool is the default pool).
void* bobTaskPoolCreate(int64_t threads);
void* bobTaskStartIn(void* taskPool, void (*run)(void* task), void* function, void* environment, uint64_t resultSize,
                     const BobElementType* resultType);
// Executors: `ui run: { … }` is Enter, the block, and Leave, which first runs what still waits. `wake` is
// the `wakeWith:` block (the environment is borrowed), or null. RunPending answers false once stopped.
void bobExecutorRequire(struct BobExecutor* executor, const char* what);
void bobExecutorEnter(struct BobExecutor* executor, void (*wake)(void* environment), void* environment);
void bobExecutorLeave(struct BobExecutor* executor);
void bobExecutorRunUntilStopped(struct BobExecutor* executor);
bool bobExecutorRunPending(struct BobExecutor* executor);
void bobExecutorStop(struct BobExecutor* executor);
void bobExecutorDestroy(struct BobExecutor* executor, void* object, void (*destroy)(void* object));
void* bobTaskStartOnExecutor(struct BobExecutor* executor, const char* what, void (*run)(void* task), void* function, void* environment,
                             uint64_t resultSize, const struct BobElementType* resultType);

// `Tasks run: { [group] … }` (`on: pool` passes the pool, borrowed, else null): a
// group holds a reference to each task added to it; wait waits for all of them,
// lets go of them and frees the group.
void* bobTaskGroupCreate(void* taskPool);
void bobTaskGroupAdd(void* group, void* task);
void bobTaskGroupWait(void* group);
// For the exit path: waits for finished tasks to let go; false while any still runs.
bool bobTasksQuiesce();
// @[shareable] objects (design §10.4 decision 6); `turn` is the object's BobTurn and
// `what` names the message ("Cache at:") for the re-entry trap. A plain send from
// outside enters and leaves around the call; an @[async] one queues a task.
void bobTurnEnter(void* turn, const char* what);
void bobTurnLeave(void* turn);
// Around a protocol's contract checked inside the object's own message (+1, then -1):
// a send back into the object from its thread meanwhile runs nested instead of trapping.
void bobTurnContract(void* turn, int32_t delta);
void* bobTaskStartOn(void* turn, const char* what, void (*run)(void* task), void* function, void* environment, uint64_t resultSize,
                     const BobElementType* resultType);
// @[mutex] fields (design §10.4 decision 7): `mutex` is the field's BobMutex, `name` the
// field (for traps). Wait is `waitUntil:then:` with its condition false: it gives up
// the lock until the next unlock, then holds it again.
void bobMutexLock(void* mutex, const char* name);
void bobMutexUnlock(void* mutex);
void bobMutexWait(void* mutex, const char* name);
// `Semaphore count: n` (owned; traps if n < 0), `acquire` and `release`.
void* bobSemaphoreCreate(int64_t count);
void bobSemaphoreAcquire(void* semaphore);
void bobSemaphoreRelease(void* semaphore);
// Interrupt handlers that own their data (design §6.8 decision 8), freestanding only
// except bind and pin. `word` is a @[spinLock] field's lock word; lock answers the
// flags to restore. `slot` is a handler's bound object.
uint64_t bobSpinLock(void* word, const char* name);
void bobSpinUnlock(void* word, uint64_t flags);
void bobInterruptBind(void** slot, void* object, const char* handler);
void bobPin(void* object);
// `item` is a @[deferred] message's work item in `object`; `run` its body.
void bobDeferredQueue(void* item, void* object, void (*run)(void* object));
int64_t bobDeferredRun();
// The generated `copy` of a shareable class that would share a field that isn't shareable.
[[noreturn]] void bobShareableCopyTrap(const char* className, const char* fieldName);
// The generated `copy` of a class whose chain has a `destroy` (two copies would free one resource).
[[noreturn]] void bobDestroyCopyTrap(const char* className, const char* destroyingClass);

// Strings: 16-byte BobStr values (objectModel.h), passed by address so the C ABI
// is the same everywhere; zeroed is the empty string. Arguments are borrowed;
// results go to `out` and are owned (+1).
void bobStringFromBytes(const uint8_t* bytes, uint64_t count, BobStr* out);
void bobStringConcat(const BobStr* a, const BobStr* b, BobStr* out);
// `a + b + c …`: one allocation at most; `parts` is an array of values.
void bobStringConcatN(const BobStr* parts, uint64_t partCount, BobStr* out);
// `s := s + a …`: appends to the variable in place when nothing else holds its buffer.
void bobStringAppend(BobStr* slot, const BobStr* parts, uint64_t partCount);
int32_t bobStringCompare(const BobStr* a, const BobStr* b);
bool bobStringEquals(const BobStr* a, const BobStr* b);
// Hashes, all made with the seed: the one containers use for a string key; what `x hash` answers, from a word that
// is equal for equal values; and `hash` with one more value, for a tuple's elements or an enum's payload.
uint64_t bobStringHash(const BobStr* s);
uint64_t bobHashWord(uint64_t word);
uint64_t bobHashCombine(uint64_t hash, uint64_t value);
int64_t bobStringByteCount(const BobStr* s);
int64_t bobStringCodepointCount(const BobStr* s);
int64_t bobStringGraphemeCount(const BobStr* s);
uint8_t bobStringByteAt(const BobStr* s, int64_t index);
// Decodes the codepoint at *offset and advances it.
uint32_t bobStringDecodeAt(const BobStr* s, int64_t* offset);
// The end of the grapheme cluster starting at `offset`.
int64_t bobStringNextGrapheme(const BobStr* s, int64_t offset);
void bobStringSlice(const BobStr* s, int64_t from, int64_t to, BobStr* out);
// kind: 0 startsWith:, 1 endsWith:, 2 includesSubstring:
bool bobStringPredicate(const BobStr* s, const BobStr* t, int32_t kind);
void* bobStringSplit(const BobStr* s, const BobStr* separator);
void bobStringJoin(const BobStr* separator, void* strings, BobStr* out);
// Empty and *ok = 0 when the bytes aren't valid UTF-8 (unless lossy).
void bobStringFromUtf8(void* byteArray, int32_t lossy, int32_t* ok, BobStr* out);
void* bobStringToUtf8(const BobStr* s);
void bobStringFromInteger(int64_t value, int32_t isUnsigned, BobStr* out);
void bobStringFromReal(double value, BobStr* out);
void bobStringFromBool(bool value, BobStr* out);
void bobStringFromChar(uint32_t codepoint, BobStr* out);
// Strings for C (design §6.9 step 2, cStrings.cpp): a NUL-terminated copy in `buffer` when it
// fits in `capacity` units, else on the heap; free it with bobCStringFree(result, buffer).
// A NUL inside traps (nulInCString).
uint8_t* bobStringToCUtf8(const BobStr* s, uint8_t* buffer, uint64_t capacity);
uint16_t* bobStringToCUtf16(const BobStr* s, uint16_t* buffer, uint64_t capacity);
void bobCStringFree(void* converted, void* buffer);
int64_t bobStringUtf16Count(const BobStr* s);
// `s` and a NUL in the caller's `capacity` units, or a trap (bufferTooSmall, nulInCString);
// answers the units written, less the NUL.
int64_t bobStringUtf16Into(const BobStr* s, uint16_t* buffer, int64_t capacity);
// From C: `count` units, or up to the NUL when negative; ill-formed input becomes U+FFFD.
void bobStringFromCString(const uint8_t* bytes, int64_t count, BobStr* out);
void bobStringFromUtf16(const uint16_t* units, int64_t count, BobStr* out);
// Element callbacks for a container of strings (a descriptor's retain/release).
void bobStringRetainElement(void* element);
void bobStringReleaseElement(void* element);

// Arrays. `slot` is the address of the variable or field holding the array.
void* bobArrayNew(const BobElementType* element, uint64_t capacity);
// Appends a copy of the element's bytes; ownership of the element moves in.
void bobArrayPush(void** slot, const void* element, const BobElementType* type);
// Makes the array in *slot unshared (copying it if needed) and returns its elements.
uint8_t* bobArrayMakeUnique(void** slot, const BobElementType* type);
// Moves the last element out into `out` (owned by the caller).
void bobArrayRemoveLast(void** slot, void* out, const BobElementType* type);
bool bobArrayIncludes(void* array, const void* element);

// Tables (dictionary, hashtable, set). Keys and values are moved in.
void* bobTableAt(void* table, const void* key);
void bobTableAtPut(void** slot, const void* key, const void* value, const BobElementType* keyType, const BobElementType* valueType);
bool bobTableRemove(void** slot, const void* key, const BobElementType* keyType, const BobElementType* valueType);
int64_t bobTableCount(void* table);
// The next occupied entry at or after `index`, or -1.
int64_t bobTableNext(void* table, int64_t index);
void* bobTableKeyAt(void* table, int64_t index);
void* bobTableValueAt(void* table, int64_t index);
void* bobTableKeys(void* table);
void* bobTableValues(void* table);

}
