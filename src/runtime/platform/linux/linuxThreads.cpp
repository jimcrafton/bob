#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "platform.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <time.h>

// Threads: the only file that uses pthread (docs/bob-proposal-linux-port.md §3.2).

namespace {

using bob::runtime::ThreadOptions;
using bob::runtime::ThreadStart;

class Locked {
public:
    explicit Locked(pthread_mutex_t& mutex) : mutex_(mutex) { pthread_mutex_lock(&mutex_); }
    ~Locked() { pthread_mutex_unlock(&mutex_); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;

private:
    pthread_mutex_t& mutex_;
};

// An event (`count` is what it was set to, 0 before) or a semaphore.
struct Waitable {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    int64_t count;
};

// A thread that bob started, from before it runs until it has ended and nobody holds its handle. The handle is
// its pthread_t, which stays valid, and isn't given to another thread, until the thread is detached.
struct Thread {
    void (*entry)(void*);
    void* argument;
    // Until `ready` is set; null without options.
    const ThreadOptions* options;
    Waitable* ready;
    // The thread itself is one.
    uint32_t references;
    pthread_t id;
    Thread* next;
    Thread* previous;
};

// Memory for both, which isn't from bob's heap: a thread frees some after its own heap has gone. Its pages are
// never given back, so the thread that sets an event may still be in pthread_mutex_unlock, about to wake
// somebody at that address, when the thread it woke has closed the event.
union Slot {
    Slot* next;
    Waitable waitable;
    Thread thread;
};

pthread_mutex_t slotsLock = PTHREAD_MUTEX_INITIALIZER;
Slot* freeSlots = nullptr;

Slot* takeSlot()
{
    const Locked locked(slotsLock);
    if (freeSlots == nullptr) {
        constexpr uint64_t pages = 4;
        auto* made = static_cast<Slot*>(bob::runtime::platformAllocatePages(pages));
        if (made == nullptr) {
            return nullptr;
        }
        for (uint64_t i = 0; i < pages * bob::abi::platformPageSize / sizeof(Slot); ++i) {
            made[i].next = freeSlots;
            freeSlots = &made[i];
        }
    }
    Slot* slot = freeSlots;
    freeSlots = slot->next;
    return slot;
}

void giveSlot(void* used)
{
    auto* slot = static_cast<Slot*>(used);
    const Locked locked(slotsLock);
    slot->next = freeSlots;
    freeSlots = slot;
}

Waitable* makeWaitable()
{
    Slot* slot = takeSlot();
    if (slot == nullptr) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    Waitable* made = &slot->waitable;
    pthread_mutex_init(&made->mutex, nullptr);
    pthread_cond_init(&made->changed, nullptr);
    made->count = 0;
    return made;
}

Waitable* waitableOf(int64_t handle)
{
    return reinterpret_cast<Waitable*>(handle);
}

void closeWaitable(Waitable* waitable)
{
    if (waitable != nullptr) {
        pthread_cond_destroy(&waitable->changed);
        pthread_mutex_destroy(&waitable->mutex);
        giveSlot(waitable);
    }
}

// Always through the mutex: a waiter that has seen the event set closes it, so nobody may still be setting it.
void setEvent(Waitable* event, int64_t to = 1)
{
    const Locked locked(event->mutex);
    event->count = to;
    pthread_cond_broadcast(&event->changed);
}

int64_t waitForEvent(Waitable* event)
{
    const Locked locked(event->mutex);
    while (event->count == 0) {
        pthread_cond_wait(&event->changed, &event->mutex);
    }
    return event->count;
}

// The processors the program may use: the first thread's when it starts another. A thread inherits its
// creator's, so from then on a pinned thread's own aren't the program's. Room for 8192.
struct Processors {
    unsigned long bits[128];
    size_t size;   // 0: unknown
    uint32_t count;
};

pthread_mutex_t processorsLock = PTHREAD_MUTEX_INITIALIZER;
bool processorsKnown = false;
Processors processors;

const Processors& programProcessors()
{
    const Locked locked(processorsLock);
    if (!processorsKnown) {
        processorsKnown = true;
        if (sched_getaffinity(0, sizeof(processors.bits), reinterpret_cast<cpu_set_t*>(processors.bits)) == 0) {
            processors.size = sizeof(processors.bits);
            for (unsigned long word : processors.bits) {
                processors.count += static_cast<uint32_t>(__builtin_popcountl(word));
            }
        }
    }
    return processors;
}

// What each thread has of its own, reached without a call into libc.
#define BOB_THREAD_VALUE __attribute__((tls_model("initial-exec"))) constinit thread_local
BOB_THREAD_VALUE void* threadValue = nullptr;
BOB_THREAD_VALUE uint64_t threadNumber = 0;
// Started with `processors:`, so what it starts must get the program's back.
BOB_THREAD_VALUE bool isPinned = false;

volatile int64_t threadsNumbered = 0;

// Only for debuggers and profilers. Linux keeps 15 bytes: a longer name is cut before the character that
// doesn't fit.
void nameThread(const uint8_t* name, uint64_t count)
{
    constexpr uint64_t most = 15;
    char cut[most + 1] = {};
    uint64_t length = count < most ? count : most;
    while (length > 0 && length < count && (name[length] & 0xC0) == 0x80) {
        --length;
    }
    for (uint64_t i = 0; i < length; ++i) {
        cut[i] = static_cast<char>(name[i]);
    }
    pthread_setname_np(pthread_self(), cut);
}

// Relative to the program's own. A thread's nice value is its own on Linux, whatever POSIX says.
bool changeNice(int change)
{
    errno = 0;
    const int now = getpriority(PRIO_PROCESS, 0);
    return (now != -1 || errno == 0) && setpriority(PRIO_PROCESS, 0, now + change) == 0;
}

// design.md §11.7 LD4. What a high or realtime thread starts doesn't inherit it; Linux offers no such thing for
// idle and low, and lets only privileged threads go back up.
bool setPriority(int32_t priority)
{
    sched_param none = {};
    sched_param first = {};
    first.sched_priority = 1;   // already before every thread that isn't realtime
    switch (static_cast<bob::abi::ThreadPriority>(priority)) {
    case bob::abi::ThreadPriority::idle:
        return sched_setscheduler(0, SCHED_IDLE, &none) == 0;
    case bob::abi::ThreadPriority::low:
        return changeNice(10);
    case bob::abi::ThreadPriority::high:
        return sched_setscheduler(0, SCHED_OTHER | SCHED_RESET_ON_FORK, &none) == 0 && changeNice(-10);
    case bob::abi::ThreadPriority::realtime:
        return sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &first) == 0;
    default:
        return true;
    }
}

// Every thread that bob started and hasn't detached. Held while one is created, so it finds itself here.
pthread_mutex_t threadsLock = PTHREAD_MUTEX_INITIALIZER;
Thread* threads = nullptr;

// With threadsLock held.
Thread* findThread(int64_t handle)
{
    Thread* thread = threads;
    while (thread != nullptr && static_cast<int64_t>(thread->id) != handle) {
        thread = thread->next;
    }
    return thread;
}

// With threadsLock held.
void forgetThread(Thread* thread)
{
    (thread->previous != nullptr ? thread->previous->next : threads) = thread->next;
    if (thread->next != nullptr) {
        thread->next->previous = thread->previous;
    }
    giveSlot(thread);
}

// With threadsLock held. Detaching never waits: it frees a thread that has ended, and lets a running one free itself.
void releaseThread(Thread* thread)
{
    if (--thread->references == 0) {
        const pthread_t id = thread->id;
        forgetThread(thread);
        pthread_detach(id);
    }
}

// What `Thread::ready` is set to.
constexpr int64_t optionsSet = 1;
constexpr int64_t optionsRefused = 2;

void* threadMain(void* argument)
{
    auto* thread = static_cast<Thread*>(argument);
    if (const ThreadOptions* options = thread->options) {
        isPinned = options->processors != 0;
        if (options->nameCount != 0) {
            nameThread(options->name, options->nameCount);
        }
        const bool isSet = options->priority == bob::abi::threadOptionUnset || setPriority(options->priority);
        // From here on the options may be gone, and the record too if that failed.
        setEvent(thread->ready, isSet ? optionsSet : optionsRefused);
        if (!isSet) {
            return nullptr;
        }
    }
    thread->entry(thread->argument);
    // The runtime's state for it has gone. A C library's own cleanup, which comes next, may still call bob: that
    // registers the thread again, as one of C's.
    threadValue = nullptr;
    const Locked locked(threadsLock);
    releaseThread(thread);
    return nullptr;
}

// Creates it with what can only be set before it starts.
bool create(Thread* thread)
{
    pthread_attr_t attributes;
    if (pthread_attr_init(&attributes) != 0) {
        return false;
    }
    int error = 0;
    const ThreadOptions* options = thread->options;
    if (options != nullptr && options->stackSize != 0) {
        // In steps of 64 KB, as on Windows, which is also more than the least Linux takes.
        constexpr uint64_t step = 64 * 1024;
        const uint64_t size = options->stackSize > UINT64_MAX - step ? options->stackSize : (options->stackSize + step - 1) / step * step;
        error = pthread_attr_setstacksize(&attributes, size);
    }
    if (options != nullptr && options->processors != 0) {
        const unsigned long wanted = options->processors;
        error = error != 0 ? error : pthread_attr_setaffinity_np(&attributes, sizeof(wanted), reinterpret_cast<const cpu_set_t*>(&wanted));
    }
    else if (isPinned) {
        const Processors& all = programProcessors();
        error = error != 0 ? error : pthread_attr_setaffinity_np(&attributes, all.size, reinterpret_cast<const cpu_set_t*>(all.bits));
    }
    if (error == 0) {
        error = pthread_create(&thread->id, &attributes, threadMain, thread);
    }
    pthread_attr_destroy(&attributes);
    return error == 0;
}

// The key is only for its destructor, which runs as a thread ends, but not as the process does.
struct ThreadRoom {
    uint64_t pages;
    bool (*ended)(void* room);
};
static_assert(sizeof(ThreadRoom) == 16);   // the room follows, 16-byte aligned

pthread_mutex_t roomKeyLock = PTHREAD_MUTEX_INITIALIZER;
bool hasRoomKey = false;
pthread_key_t roomKey;

void endThreadRoom(void* value)
{
    auto* room = static_cast<ThreadRoom*>(value);
    if (room->ended(room + 1)) {
        bob::runtime::platformFreePages(room, room->pages);
    }
}

bool makeRoomKey()
{
    const Locked locked(roomKeyLock);
    hasRoomKey = hasRoomKey || pthread_key_create(&roomKey, endThreadRoom) == 0;
    return hasRoomKey;
}

}

namespace bob::runtime {

ThreadStart platformThreadStart(void (*entry)(void*), void* argument, const ThreadOptions* options, int64_t* handle)
{
    const Processors& all = programProcessors();
    if (options != nullptr && all.size != 0 && (options->processors & ~all.bits[0]) != 0) {
        return ThreadStart::badProcessor;
    }
    Slot* slot = takeSlot();
    if (slot == nullptr) {
        return ThreadStart::failed;
    }
    Thread* thread = &slot->thread;
    *thread = {entry, argument, options, options != nullptr ? makeWaitable() : nullptr, handle != nullptr ? 2u : 1u, {}, nullptr, nullptr};
    // Once created, a thread without options may end, and its record go, as soon as the lock is released.
    Waitable* ready = thread->ready;
    pthread_t id = {};
    {
        const Locked locked(threadsLock);
        if (!create(thread)) {
            closeWaitable(ready);
            giveSlot(thread);
            return ThreadStart::failed;
        }
        id = thread->id;
        thread->next = threads;
        if (threads != nullptr) {
            threads->previous = thread;
        }
        threads = thread;
    }
    if (ready != nullptr) {
        const bool isRefused = waitForEvent(ready) == optionsRefused;
        closeWaitable(ready);
        if (isRefused) {   // then the record is still here
            pthread_join(id, nullptr);
            const Locked locked(threadsLock);
            forgetThread(thread);
            return ThreadStart::failed;
        }
    }
    if (handle != nullptr) {
        *handle = static_cast<int64_t>(id);
    }
    return ThreadStart::started;
}

int64_t platformThreadHandle()
{
    return static_cast<int64_t>(pthread_self());
}

// The same handle, held once more. One of a thread that bob didn't start can't be held.
int64_t platformThreadHandleDuplicate(int64_t handle)
{
    const Locked locked(threadsLock);
    if (Thread* thread = findThread(handle)) {
        ++thread->references;
    }
    return handle;
}

void platformThreadHandleClose(int64_t handle)
{
    if (handle != 0) {
        const Locked locked(threadsLock);
        if (Thread* thread = findThread(handle)) {
            releaseThread(thread);
        }
    }
}

// COM is Windows'.
bool platformApartmentOpen(int32_t)
{
    return false;
}

void platformApartmentClose()
{
}

int64_t platformEventCreate()
{
    return reinterpret_cast<int64_t>(makeWaitable());
}

void platformEventSet(int64_t event)
{
    setEvent(waitableOf(event));
}

// By the monotonic clock, so changing the system's time changes no timeout.
bool platformEventWait(int64_t handle, int64_t timeoutNanoseconds)
{
    Waitable* event = waitableOf(handle);
    if (timeoutNanoseconds < 0) {
        waitForEvent(event);
        return true;
    }
    int64_t until = 0;
    if (timeoutNanoseconds > 0 && __builtin_add_overflow(platformMonotonicNanoseconds(), timeoutNanoseconds, &until)) {
        until = INT64_MAX;
    }
    const timespec end = {until / 1000000000, until % 1000000000};
    const Locked locked(event->mutex);
    while (event->count == 0) {
        if (timeoutNanoseconds == 0 || pthread_cond_clockwait(&event->changed, &event->mutex, CLOCK_MONOTONIC, &end) == ETIMEDOUT) {
            return event->count != 0;
        }
    }
    return true;
}

void platformEventClose(int64_t event)
{
    closeWaitable(waitableOf(event));
}

uint32_t platformProcessorCount()
{
    const uint32_t count = programProcessors().count;
    return count == 0 ? 1 : count;
}

int64_t platformSemaphoreCreate()
{
    return reinterpret_cast<int64_t>(makeWaitable());
}

void platformSemaphoreRelease(int64_t handle)
{
    Waitable* semaphore = waitableOf(handle);
    const Locked locked(semaphore->mutex);
    ++semaphore->count;
    pthread_cond_signal(&semaphore->changed);
}

void platformSemaphoreWait(int64_t handle)
{
    Waitable* semaphore = waitableOf(handle);
    const Locked locked(semaphore->mutex);
    while (semaphore->count == 0) {
        pthread_cond_wait(&semaphore->changed, &semaphore->mutex);
    }
    --semaphore->count;
}

void platformSemaphoreClose(int64_t semaphore)
{
    closeWaitable(waitableOf(semaphore));
}

void* platformThreadValue()
{
    return threadValue;
}

void platformSetThreadValue(void* value)
{
    threadValue = value;
}

bool platformThreadHasValue()
{
    return threadValue != nullptr;
}

const bool platformHasThreads = true;

void* platformThreadRoom(uint64_t size, bool (*ended)(void* room))
{
    const int error = errno;
    const uint64_t pages = (sizeof(ThreadRoom) + size + abi::platformPageSize - 1) / abi::platformPageSize;
    auto* room = makeRoomKey() ? static_cast<ThreadRoom*>(platformAllocatePages(pages)) : nullptr;
    if (room == nullptr) {
        return nullptr;
    }
    *room = {pages, ended};
    if (pthread_setspecific(roomKey, room) != 0) {
        platformFreePages(room, pages);
        return nullptr;
    }
    threadValue = room + 1;
    errno = error;
    return room + 1;
}

// The address of something each thread has.
uint64_t platformCurrentThread()
{
    return reinterpret_cast<uint64_t>(&threadValue);
}

uint64_t platformThreadNumber()
{
    if (threadNumber == 0) {
        threadNumber = static_cast<uint64_t>(atomic::fetchAdd(&threadsNumbered, 1)) + 1;
    }
    return threadNumber;
}

}
