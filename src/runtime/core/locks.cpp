// @[mutex] fields and Semaphore (design §10.4 decision 7). Both keep a FIFO of
// waiting threads, each with its own event, and hand the lock (or a unit of the
// count) straight to the first one; a pool worker that waits is replaced, as in
// `wait`. A @[mutex]'s `waitUntil:then:` parks threads until the next release,
// which moves them back to the lock's queue to test their condition again.

#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "platform.h"
#include "runtimeInternal.h"
#include "atomics.h"

namespace atomic = bob::runtime::atomic;
using namespace bob::runtime;

struct BobLockWaiter {
    BobLockWaiter* next;
    int64_t event;
    uint64_t thread;
};

namespace {

void writeError(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text), length);
}

void lockGuard(volatile uint32_t* guard)
{
    while (atomic::exchange(guard, 1) != 0) {
        while (*guard != 0) {
            atomic::spinPause();
        }
    }
}

void unlockGuard(volatile uint32_t* guard)
{
    atomic::exchange(guard, 0);
}

void append(BobLockWaiter*& head, BobLockWaiter*& tail, BobLockWaiter* waiter)
{
    waiter->next = nullptr;
    if (tail == nullptr) {
        head = waiter;
    }
    else {
        tail->next = waiter;
    }
    tail = waiter;
}

BobLockWaiter* pop(BobLockWaiter*& head, BobLockWaiter*& tail)
{
    BobLockWaiter* first = head;
    head = first->next;
    if (head == nullptr) {
        tail = nullptr;
    }
    return first;
}

// Nothing else is running, so nothing could ever wake this thread.
[[noreturn]] void trapAlone(const char* what, const char* name)
{
    writeError("bob: ");
    writeError(what);
    if (name != nullptr) {
        writeError(" '");
        writeError(name);
        writeError("'");
    }
    writeError(", but no other task is running to change it\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::waitAlone));
}

// Called with the guard held, by the thread giving up the lock: hands it to the
// first waiter (or leaves it free) and releases the guard.
void handOff(BobMutex* mutex)
{
    if (mutex->head == nullptr) {
        mutex->owner = 0;
        unlockGuard(&mutex->guard);
        return;
    }
    BobLockWaiter* next = pop(mutex->head, mutex->tail);
    mutex->owner = next->thread;
    unlockGuard(&mutex->guard);
    platformEventSet(next->event);
}

void waitForHandOff(BobLockWaiter* waiter)
{
    waitForEvent(waiter->event, -1);
    platformEventClose(waiter->event);
}

struct BobSemaphore {
    BobObjectHeader header;
    volatile uint32_t guard;
    uint32_t reserved;
    int64_t count;
    BobLockWaiter* head;
    BobLockWaiter* tail;
};

}

extern "C" {

// `field use: { … }`: `name` is the field, for the traps.
void bobMutexLock(void* object, const char* name)
{
    auto* mutex = static_cast<BobMutex*>(object);
    uint64_t me = platformCurrentThread();
    lockGuard(&mutex->guard);
    if (mutex->owner == me) {
        unlockGuard(&mutex->guard);
        writeError("bob: the lock of @[mutex] '");
        writeError(name);
        writeError("' was taken again by the thread already holding it (a 'use:' inside its own 'use:')\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::lockReentry));
    }
    if (mutex->owner == 0 && mutex->head == nullptr) {
        mutex->owner = me;
        unlockGuard(&mutex->guard);
        return;
    }
    BobLockWaiter waiter{nullptr, platformEventCreate(), me};
    append(mutex->head, mutex->tail, &waiter);
    unlockGuard(&mutex->guard);
    waitForHandOff(&waiter);
}

// Every release lets parked `waitUntil:` threads test their conditions again.
void bobMutexUnlock(void* object)
{
    auto* mutex = static_cast<BobMutex*>(object);
    lockGuard(&mutex->guard);
    while (mutex->parkedHead != nullptr) {
        append(mutex->head, mutex->tail, pop(mutex->parkedHead, mutex->parkedTail));
    }
    handOff(mutex);
}

// `waitUntil:then:` with its condition false: give up the lock until the next
// release, then hold it again.
void bobMutexWait(void* object, const char* name)
{
    auto* mutex = static_cast<BobMutex*>(object);
    if (runningTasks() == 0) {
        trapAlone("'waitUntil:' is waiting for the condition on @[mutex]", name);
    }
    BobLockWaiter waiter{nullptr, platformEventCreate(), platformCurrentThread()};
    lockGuard(&mutex->guard);
    append(mutex->parkedHead, mutex->parkedTail, &waiter);
    handOff(mutex);
    waitForHandOff(&waiter);
}

BobClass bobSemaphoreClass = {nullptr, nullptr, 0, nullptr, nullptr, 0, 0, nullptr};

void* bobSemaphoreCreate(int64_t count)
{
    if (count < 0) {
        writeError("bob: 'Semaphore count:' takes 0 or more\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::valueOutOfRange));
    }
    auto* semaphore = static_cast<BobSemaphore*>(bobAllocBuffer(&bobSemaphoreClass, sizeof(BobSemaphore)));
    semaphore->guard = 0;
    semaphore->count = count;
    semaphore->head = nullptr;
    semaphore->tail = nullptr;
    return semaphore;
}

void bobSemaphoreAcquire(void* object)
{
    auto* semaphore = static_cast<BobSemaphore*>(object);
    lockGuard(&semaphore->guard);
    if (semaphore->count > 0) {
        --semaphore->count;
        unlockGuard(&semaphore->guard);
        return;
    }
    if (runningTasks() == 0) {
        unlockGuard(&semaphore->guard);
        trapAlone("'acquire' is waiting for a Semaphore whose count is 0", nullptr);
    }
    BobLockWaiter waiter{nullptr, platformEventCreate(), platformCurrentThread()};
    append(semaphore->head, semaphore->tail, &waiter);
    unlockGuard(&semaphore->guard);
    waitForHandOff(&waiter);
}

// Hands the unit straight to the first waiter, if there is one.
void bobSemaphoreRelease(void* object)
{
    auto* semaphore = static_cast<BobSemaphore*>(object);
    lockGuard(&semaphore->guard);
    if (semaphore->head == nullptr) {
        ++semaphore->count;
        unlockGuard(&semaphore->guard);
        return;
    }
    BobLockWaiter* next = pop(semaphore->head, semaphore->tail);
    unlockGuard(&semaphore->guard);
    platformEventSet(next->event);
}

}
