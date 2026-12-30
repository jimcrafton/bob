#pragma once

#include "atomics.h"

#include <cstdint>

// How the runtime's threads wait (docs/porting.md "Waiting"): on a word in memory, spinning for a few
// microseconds first, as most waits are over by then. The OS is asked only to put a thread to sleep, and
// to wake one that is asleep.
namespace bob::runtime {

// Until `*word` isn't `value`, or `timeoutNanoseconds` pass (< 0: for ever); true when it isn't. A
// default-pool worker is replaced while it sleeps here. `sleeping` is 1 meanwhile: whoever changes the word
// needs to wake it only then.
bool waitWhile(const volatile uint32_t* word, uint32_t value, int64_t timeoutNanoseconds, volatile uint32_t* sleeping);

// A lock for a few instructions at a time, 0 when free. A thread that finds it taken spins, then sleeps:
// its holder may have lost the processor.
void lockWord(volatile uint32_t* word);
void unlockWord(volatile uint32_t* word);

// Around a sleep: a default-pool worker is replaced for as long as it lasts.
class WorkerSleeps {
public:
    WorkerSleeps();
    ~WorkerSleeps();
    WorkerSleeps(const WorkerSleeps&) = delete;
    WorkerSleeps& operator=(const WorkerSleeps&) = delete;

private:
    void* pool_;
};

// Something that happens once. Zeroed, it hasn't. The memory may be gone as soon as a waiter has seen it.
class Signal {
public:
    bool isSet() const { return atomic::load(&state_) == happened; }
    void set();
    bool wait(int64_t timeoutNanoseconds);

private:
    static constexpr uint32_t awaited = 1;
    static constexpr uint32_t happened = 2;
    volatile uint32_t state_;
};

// Counts what arrives for a pool's workers, which sleep while there's nothing. Zeroed, nothing has.
class Arrivals {
public:
    void add();
    // Takes one. May come back without one (false) when `wakeAll` was called.
    bool take();
    void wakeAll();

private:
    bool tryTake();

    volatile uint32_t count_;
    volatile uint32_t spinning_;
    volatile uint32_t sleeping_;
};

}
