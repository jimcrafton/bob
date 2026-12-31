#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "common/stackOverflow.h"
#include "platform.h"

#include <errno.h>
#include <os/os_sync_wait_on_address.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sched.h>
#include <sys/sysctl.h>

// Threads: the only file that uses pthread (docs/bob-proposal-macos-port.md). The records and handles work as in
// platform/linux/linuxThreads.cpp.

namespace {

using bob::runtime::ThreadOptions;
using bob::runtime::ThreadStart;
namespace atomic = bob::runtime::atomic;

class Locked {
public:
    explicit Locked(pthread_mutex_t& mutex) : mutex_(mutex) { pthread_mutex_lock(&mutex_); }
    ~Locked() { pthread_mutex_unlock(&mutex_); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;

private:
    pthread_mutex_t& mutex_;
};

// A thread that bob started, from before it runs until it has ended and nobody holds its handle. The handle is
// its pthread_t, which stays valid, and isn't given to another thread, until the thread is detached.
struct Thread {
    void (*entry)(void*);
    void* argument;
    // Until `*ready` is set; null without options.
    const ThreadOptions* options;
    volatile uint32_t* ready;
    // The thread itself is one.
    uint32_t references;
    pthread_t id;
    Thread* next;
    Thread* previous;
};

// Their memory, which isn't from bob's heap: a thread lets go of its own after its heap has gone. Its pages are
// never given back.
union Slot {
    Slot* next;
    Thread thread;
};

pthread_mutex_t slotsLock = PTHREAD_MUTEX_INITIALIZER;
Slot* freeSlots = nullptr;

Slot* takeSlot()
{
    const Locked locked(slotsLock);
    if (freeSlots == nullptr) {
        auto* made = static_cast<Slot*>(bob::runtime::platformAllocatePages(1));
        if (made == nullptr) {
            return nullptr;
        }
        for (uint64_t i = 0; i < bob::abi::platformPageSize / sizeof(Slot); ++i) {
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

// The thread's value is under a pthread key, which here is a load from a register away. Not `thread_local`: dyld
// frees those as a thread ends, perhaps before the destructor below.
struct Keys {
    pthread_key_t value;
    pthread_key_t room;
};

// The key is for its destructor, which runs as a thread ends, but not as the process does.
struct ThreadRoom {
    uint64_t pages;
    bool (*ended)(void* room);
};
static_assert(sizeof(ThreadRoom) == 16);   // the room follows, 16-byte aligned

void endThreadRoom(void* value)
{
    auto* room = static_cast<ThreadRoom*>(value);
    // As a thread ends, macOS clears every key, with a destructor or without; `ended` needs the value.
    bob::runtime::platformSetThreadValue(room + 1);
    if (room->ended(room + 1)) {
        bob::runtime::platformFreePages(room, room->pages);
    }
}

pthread_mutex_t keysLock = PTHREAD_MUTEX_INITIALIZER;
Keys keys;
volatile uint32_t hasKeys = 0;

bool makeKeys()
{
    if (atomic::load(&hasKeys) != 0) {
        return true;
    }
    const Locked locked(keysLock);
    if (atomic::load(&hasKeys) == 0) {
        if (pthread_key_create(&keys.value, nullptr) != 0 || pthread_key_create(&keys.room, endThreadRoom) != 0) {
            return false;
        }
        atomic::store(&hasKeys, 1);
    }
    return true;
}

// Only for debuggers and profilers. macOS keeps 63 bytes and refuses more: a longer name is cut before the
// character that doesn't fit.
void nameThread(const uint8_t* name, uint64_t count)
{
    constexpr uint64_t most = 63;
    char cut[most + 1] = {};
    uint64_t length = count < most ? count : most;
    while (length > 0 && length < count && (name[length] & 0xC0) == 0x80) {
        --length;
    }
    for (uint64_t i = 0; i < length; ++i) {
        cut[i] = static_cast<char>(name[i]);
    }
    pthread_setname_np(cut);
}

// Quality-of-service classes, which also choose between the fast and the efficient cores; realtime is a fixed
// priority above them all. Nothing here needs special rights.
bool setPriority(int32_t priority)
{
    switch (static_cast<bob::abi::ThreadPriority>(priority)) {
    case bob::abi::ThreadPriority::idle:
        return pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0) == 0;
    case bob::abi::ThreadPriority::low:
        return pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0;
    case bob::abi::ThreadPriority::high:
        return pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;
    case bob::abi::ThreadPriority::realtime: {
        sched_param highest = {};
        highest.sched_priority = sched_get_priority_max(SCHED_FIFO);
        return pthread_setschedparam(pthread_self(), SCHED_FIFO, &highest) == 0;
    }
    default:
        return true;
    }
}

// Every thread that bob started and hasn't detached. Held while one is created, so it finds itself here.
pthread_mutex_t threadsLock = PTHREAD_MUTEX_INITIALIZER;
Thread* threads = nullptr;

int64_t handleOf(pthread_t id)
{
    return reinterpret_cast<int64_t>(id);
}

// With threadsLock held.
Thread* findThread(int64_t handle)
{
    Thread* thread = threads;
    while (thread != nullptr && handleOf(thread->id) != handle) {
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
constexpr uint32_t optionsSet = 1;
constexpr uint32_t optionsRefused = 2;

void* threadMain(void* argument)
{
    const bob::runtime::SignalStack signalStack;
    auto* thread = static_cast<Thread*>(argument);
    if (const ThreadOptions* options = thread->options) {
        if (options->nameCount != 0) {
            nameThread(options->name, options->nameCount);
        }
        const bool isSet = options->priority == bob::abi::threadOptionUnset || setPriority(options->priority);
        volatile uint32_t* ready = thread->ready;
        // From here on the options and `*ready` may be gone, and the record too if that failed.
        atomic::store(ready, isSet ? optionsSet : optionsRefused);
        bob::runtime::platformWakeOne(ready);
        if (!isSet) {
            return nullptr;
        }
    }
    thread->entry(thread->argument);
    // The runtime's state for it has gone. A C library's own cleanup, which comes next, may still call bob: that
    // registers the thread again, as one of C's.
    bob::runtime::platformSetThreadValue(nullptr);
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
    // As much as the first thread has: macOS gives others 512 KB. Only what's used takes memory.
    uint64_t size = uint64_t(8) << 20;
    if (thread->options != nullptr && thread->options->stackSize != 0) {
        // In steps of 64 KB, as on Windows. One that can't be rounded up is refused below.
        constexpr uint64_t step = 64 * 1024;
        size = thread->options->stackSize;
        size = size > UINT64_MAX - step ? size : (size + step - 1) / step * step;
    }
    int error = pthread_attr_setstacksize(&attributes, size);
    if (error == 0) {
        error = pthread_create(&thread->id, &attributes, threadMain, thread);
    }
    pthread_attr_destroy(&attributes);
    return error == 0;
}

}

namespace bob::runtime {

ThreadStart platformThreadStart(void (*entry)(void*), void* argument, const ThreadOptions* options, int64_t* handle)
{
    if (options != nullptr && options->processors != 0) {
        const uint32_t count = platformProcessorCount();
        const uint64_t all = count >= 64 ? ~uint64_t(0) : (uint64_t(1) << count) - 1;
        if ((options->processors & ~all) != 0) {
            return ThreadStart::badProcessor;
        }
        // Apple's arm64 has no way to keep a thread on some of them, so only all of them will do.
        if (options->processors != all) {
            return ThreadStart::failed;
        }
    }
    Slot* slot = makeKeys() ? takeSlot() : nullptr;
    if (slot == nullptr) {
        return ThreadStart::failed;
    }
    volatile uint32_t ready = 0;
    Thread* thread = &slot->thread;
    *thread = {entry, argument, options, options != nullptr ? &ready : nullptr, handle != nullptr ? 2u : 1u, {}, nullptr, nullptr};
    // Once created, a thread without options may end, and its record go, as soon as the lock is released.
    pthread_t id = {};
    {
        const Locked locked(threadsLock);
        if (!create(thread)) {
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
    if (options != nullptr) {
        while (atomic::load(&ready) == 0) {
            platformWaitWhile(&ready, 0, -1);
        }
        if (ready == optionsRefused) {   // then the record is still here
            pthread_join(id, nullptr);
            const Locked locked(threadsLock);
            forgetThread(thread);
            return ThreadStart::failed;
        }
    }
    if (handle != nullptr) {
        *handle = handleOf(id);
    }
    return ThreadStart::started;
}

int64_t platformThreadHandle()
{
    return handleOf(pthread_self());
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

// macOS's futex, public since 14.4: the system compares the word and puts the thread to sleep in one step. The
// timeout goes by the clock of platformMonotonicNanoseconds. These may run between a C call and the program's look
// at its `errno`, so they leave that alone.
void platformWaitWhile(const volatile uint32_t* word, uint32_t value, int64_t timeoutNanoseconds)
{
    const int error = errno;
    void* address = const_cast<uint32_t*>(word);
    if (timeoutNanoseconds < 0) {
        os_sync_wait_on_address(address, value, sizeof(value), OS_SYNC_WAIT_ON_ADDRESS_NONE);
    }
    else if (timeoutNanoseconds > 0) {
        // The caller looks again after an early return, so a day is as good as a century, and can't overflow.
        constexpr int64_t day = int64_t(24) * 3600 * 1000000000;
        os_sync_wait_on_address_with_timeout(address, value, sizeof(value), OS_SYNC_WAIT_ON_ADDRESS_NONE, OS_CLOCK_MACH_ABSOLUTE_TIME,
                                             static_cast<uint64_t>(timeoutNanoseconds < day ? timeoutNanoseconds : day));
    }
    errno = error;
}

void platformWakeOne(const volatile uint32_t* word)
{
    const int error = errno;
    os_sync_wake_by_address_any(const_cast<uint32_t*>(word), sizeof(*word), OS_SYNC_WAKE_BY_ADDRESS_NONE);
    errno = error;
}

void platformWakeAll(const volatile uint32_t* word)
{
    const int error = errno;
    os_sync_wake_by_address_all(const_cast<uint32_t*>(word), sizeof(*word), OS_SYNC_WAKE_BY_ADDRESS_NONE);
    errno = error;
}

uint32_t platformProcessorCount()
{
    static volatile uint32_t known = 0;
    uint32_t count = atomic::load(&known);
    if (count == 0) {
        int32_t found = 0;
        size_t size = sizeof(found);
        count = sysctlbyname("hw.logicalcpu", &found, &size, nullptr, 0) == 0 && found > 0 ? static_cast<uint32_t>(found) : 1;
        atomic::store(&known, count);
    }
    return count;
}

void* platformThreadValue()
{
    if (atomic::load(&hasKeys) == 0) {
        return nullptr;
    }
    if (void* value = pthread_getspecific(keys.value)) {
        return value;
    }
    // A C library's destructor may call bob after the value has been cleared and before the room has ended.
    auto* room = static_cast<ThreadRoom*>(pthread_getspecific(keys.room));
    return room != nullptr ? room + 1 : nullptr;
}

void platformSetThreadValue(void* value)
{
    if (makeKeys()) {
        pthread_setspecific(keys.value, value);
    }
}

bool platformThreadHasValue()
{
    return platformThreadValue() != nullptr;
}

const bool platformHasThreads = true;

void* platformThreadRoom(uint64_t size, bool (*ended)(void* room))
{
    const int error = errno;
    const uint64_t pages = (sizeof(ThreadRoom) + size + abi::platformPageSize - 1) / abi::platformPageSize;
    auto* room = makeKeys() ? static_cast<ThreadRoom*>(platformAllocatePages(pages)) : nullptr;
    if (room == nullptr) {
        return nullptr;
    }
    *room = {pages, ended};
    if (pthread_setspecific(keys.room, room) != 0) {
        platformFreePages(room, pages);
        return nullptr;
    }
    platformSetThreadValue(room + 1);
    errno = error;
    return room + 1;
}

uint64_t platformCurrentThread()
{
    return reinterpret_cast<uint64_t>(pthread_self());
}

// The system's own number, which it gives to no other thread until the machine restarts.
uint64_t platformThreadNumber()
{
    uint64_t number = 0;
    pthread_threadid_np(nullptr, &number);
    return number;
}

}
