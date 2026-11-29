#pragma once

#include <cstdint>

struct BobString;
struct BobElementType;

// Helpers shared by the runtime's own source files (not called by generated code).
namespace bob::runtime {

void copyBytes(void* dest, const void* src, uint64_t count);
bool sameBytes(const void* a, const void* b, uint64_t count);
int32_t compareBytes(const uint8_t* x, const uint8_t* y, uint64_t count);
const uint8_t* stringBytes(void* s);
uint64_t stringCount(void* s);
BobString* newString(uint64_t count);
// A string of the bytes, each invalid UTF-8 byte replaced by U+FFFD; owned.
void* stringFromBytesLossy(const uint8_t* bytes, uint64_t count);

// Element callbacks for containers of strings or other single-pointer values.
void retainPointer(void* element);
void releasePointer(void* element);

// Set (once, never cleared) when the first task starts another thread. Until
// then the runtime's locks are free: a single-threaded program pays one branch.
extern volatile bool multithreaded;

// A spin lock that's a no-op while the program has one thread.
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

// tasks.cpp: wait on an event (a default-pool worker that blocks is replaced while it
// waits), and how many tasks are started and not finished.
bool waitForEvent(int64_t event, int64_t timeoutNanoseconds);
uint32_t runningTasks();

// The error-return trace (design §5.6 item 4, traces.cpp): the steps of the current
// thread's latest failure, oldest first. A step is a compiler-made constant laid out as
// the TraceStep record { kind, line, column: int32; file, message: string }.
struct TraceSite {
    int32_t kind;
    int32_t line;
    int32_t column;
    void* file;
    void* message;
};
constexpr uint32_t traceCapacity = 32;
struct BobTrace {
    uint32_t count;
    uint32_t dropped;
    const TraceSite* steps[traceCapacity];
};
BobTrace* currentTrace();

// Equality and hashing of one element, by its descriptor's `kind`.
bool elementsEqual(const BobElementType* type, const void* a, const void* b);
uint64_t elementHash(const BobElementType* type, const void* element);

}
