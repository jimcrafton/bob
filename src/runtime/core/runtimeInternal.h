#pragma once

#include "atomics.h"
#include "objectModel.h"

#include <cstdint>

struct BobElementType;

// Helpers shared by the runtime's own source files (not called by generated code).
namespace bob::runtime {

void copyBytes(void* dest, const void* src, uint64_t count);
bool sameBytes(const void* a, const void* b, uint64_t count);
int32_t compareBytes(const uint8_t* x, const uint8_t* y, uint64_t count);
// A string value's bytes and count (objectModel.h's BobStr).
const uint8_t* stringBytes(const BobStr* s);
uint64_t stringCount(const BobStr* s);
// A new owned string of `count` bytes in `out`: inline up to 15, else a heap buffer.
// Returns where to write the bytes (inside `out` for an inline one).
uint8_t* newString(BobStr* out, uint64_t count);
// A new owned string copied from the bytes, each invalid UTF-8 byte replaced by U+FFFD.
void stringFromBytesLossy(const uint8_t* bytes, uint64_t count, BobStr* out);
// The value of a runtime metadata string (immortal, so not retained).
BobStr stringOfObject(const BobString* s);
void retainString(const BobStr* s);
void releaseString(const BobStr* s);
// The element descriptor of `string`, for arrays the runtime builds.
extern const BobElementType stringElement;

// Element callbacks for containers of single-pointer values.
void retainPointer(void* element);
void releasePointer(void* element);

// Set (once, never cleared) when the first task starts another thread. Until
// then the runtime's locks are free: a single-threaded program pays one branch.
extern volatile bool multithreaded;

// A lock (waiting.h `lockWord`) that's a no-op while the program has one thread.
class SpinLock {
public:
    void lock();
    void unlock();

private:
    volatile uint32_t word_ = 0;
    bool held_ = false;
};

class LockScope {
public:
    explicit LockScope(SpinLock& lock) : lock_(lock) { lock_.lock(); }
    ~LockScope() { lock_.unlock(); }
    LockScope(const LockScope&) = delete;
    LockScope& operator=(const LockScope&) = delete;

private:
    SpinLock& lock_;
};

// tasks.cpp: how many tasks are started and not finished.
uint32_t runningTasks();
// A task that isn't queued anywhere yet, and running one that was queued on an executor, on the executor's thread.
BobTask* newTask(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType);
void runQueuedTask(BobTask* task);
// executors.cpp: whether the calling thread is in the executor's `run:`.
bool executorRunsHere(const BobExecutor* executor);
// objects.cpp: returns once no thread is flushing a method cache, as a program with one thread may.
void settleMethodCaches();

// The error-return trace (design §5.6 item 4, traces.cpp): the steps of the current
// thread's latest failure, oldest first. A step is a compiler-made constant laid out as
// the TraceStep record { kind, line, column: int32; file, message: string }.
struct TraceSite {
    int32_t kind;
    int32_t line;
    int32_t column;
    BobStr file;
    BobStr message;
};
constexpr uint32_t traceCapacity = 32;
struct BobTrace {
    uint32_t count;
    uint32_t dropped;
    const TraceSite* steps[traceCapacity];
};
BobTrace* currentTrace();

struct ThreadLocalValue;

// What the runtime keeps per thread; the platform's one thread value points to it
// (tasks.cpp). Only its own thread changes it, and only `newestLocal` is read by
// another one meanwhile.
struct ThreadState {
    void* pool;           // a pool worker's Pool (tasks.cpp)
    void* heap;           // the thread's own heap (platform/common/pageHeap.cpp)
    int64_t liveObjects;  // for the leak report: objects and bytes this thread made minus
    int64_t liveBytes;    // those it freed (may go negative; the sum over threads counts)
    ThreadState* next;    // the registry of running threads
    void** locals;        // @[threadLocal] values by slot, and newest first (threadLocals.cpp)
    ThreadLocalValue* newestLocal;   // as the program ends, its first thread asks whether there are any
    uint32_t localCount;
    uint32_t localsRemade;
    bool releasingLocals;
    bool ownThread;       // runs one task and ends with it
    bool attached;        // started by C (tasks.cpp attachThread)
    BobTrace trace;
};

// The main thread's, and every thread's until a second one exists.
extern ThreadState mainThreadState;
ThreadState* lookupThreadState();
inline ThreadState* currentThreadState()
{
    return atomic::load(&multithreaded) ? lookupThreadState() : &mainThreadState;
}
// A thread the runtime starts registers its state first and ends it last: ending
// gives its counts to the registry and its heap back for the next thread.
void beginThreadState(ThreadState* state);
// threadLocals.cpp: releases the calling thread's @[threadLocal] values (`state` is its own), and
// how many threads that bob started hold any.
void releaseThreadLocals(ThreadState* state);
uint32_t threadLocalHolders();
void endThreadState(ThreadState* state);
// Objects and bytes still allocated, over every thread (exact once tasks have quiesced).
void sumLiveCounts(int64_t& objects, int64_t& bytes);

// Equality and hashing of one element, by its descriptor's `kind`.
bool elementsEqual(const BobElementType* type, const void* a, const void* b);
uint64_t elementHash(const BobElementType* type, const void* element);
uint64_t hashBytes(const uint8_t* bytes, uint64_t count);
// The seed of every hash. A hosted platform's entry calls startHashes once, before anything is hashed and before a
// second thread: `text` is BOB_HASH_SEED's value (`count` 0: not set), and `random` is the seed without it.
void startHashes(const uint8_t* text, uint64_t count, uint64_t random);
void seedHashes(uint64_t seed);

}
