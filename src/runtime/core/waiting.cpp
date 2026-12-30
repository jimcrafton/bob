#include "waiting.h"

#include "platform.h"

namespace bob::runtime {

namespace {

constexpr int64_t spinNanoseconds = 5000;
constexpr uint32_t pausesPerLook = 8;
// More than this many workers looking for work at once only get in each other's way.
constexpr uint32_t mostSpinning = 2;

// 0 until first asked. Spinning on the only processor would keep what's awaited from running.
volatile uint32_t processors = 0;

template <typename Ready>
bool spinUntil(Ready ready)
{
    if (ready()) {
        return true;
    }
    if (atomic::load(&processors) == 0) {
        atomic::store(&processors, platformProcessorCount());
    }
    if (atomic::load(&processors) == 1) {
        return false;
    }
    const int64_t end = platformMonotonicNanoseconds() + spinNanoseconds;
    do {
        for (uint32_t i = 0; i < pausesPerLook; ++i) {
            atomic::spinPause();
            if (ready()) {
                return true;
            }
        }
    } while (platformMonotonicNanoseconds() < end);
    return false;
}

bool sleepWhile(const volatile uint32_t* word, uint32_t value, int64_t timeoutNanoseconds)
{
    const WorkerSleeps sleeps;
    if (timeoutNanoseconds < 0) {
        while (atomic::load(word) == value) {
            platformWaitWhile(word, value, -1);
        }
        return true;
    }
    const int64_t start = platformMonotonicNanoseconds();
    while (atomic::load(word) == value) {
        const int64_t left = timeoutNanoseconds - (platformMonotonicNanoseconds() - start);
        if (left <= 0) {
            return false;
        }
        platformWaitWhile(word, value, left);
    }
    return true;
}

}

void lockWord(volatile uint32_t* word)
{
    constexpr uint32_t taken = 1;
    constexpr uint32_t awaited = 2;
    if (atomic::compareExchange(word, 0, taken) == 0) {
        return;
    }
    if (spinUntil([&] { return atomic::peek(word) == 0 && atomic::compareExchange(word, 0, taken) == 0; })) {
        return;
    }
    // Others may sleep here too, so it stays `awaited` until one unlock finds nobody.
    while (atomic::exchange(word, awaited) != 0) {
        platformWaitWhile(word, awaited, -1);
    }
}

void unlockWord(volatile uint32_t* word)
{
    if (atomic::exchange(word, 0) > 1) {
        platformWakeOne(word);
    }
}

bool waitWhile(const volatile uint32_t* word, uint32_t value, int64_t timeoutNanoseconds, volatile uint32_t* sleeping)
{
    if (timeoutNanoseconds == 0) {
        return atomic::load(word) != value;
    }
    if (spinUntil([&] { return atomic::load(word) != value; })) {
        return true;
    }
    atomic::exchange(sleeping, 1);
    const bool changed = sleepWhile(word, value, timeoutNanoseconds);
    atomic::store(sleeping, 0);
    return changed;
}

void Signal::set()
{
    volatile uint32_t* word = &state_;
    if (atomic::exchange(word, happened) == awaited) {
        platformWakeAll(word);
    }
}

bool Signal::wait(int64_t timeoutNanoseconds)
{
    if (isSet() || timeoutNanoseconds == 0) {
        return isSet();
    }
    if (spinUntil([&] { return isSet(); })) {
        return true;
    }
    if (atomic::compareExchange(&state_, 0, awaited) == happened) {
        return true;
    }
    return sleepWhile(&state_, awaited, timeoutNanoseconds);
}

bool Arrivals::tryTake()
{
    uint32_t count = atomic::load(&count_);
    while (count != 0) {
        const uint32_t found = atomic::compareExchange(&count_, count, count - 1);
        if (found == count) {
            return true;
        }
        count = found;
    }
    return false;
}

void Arrivals::add()
{
    const uint32_t before = atomic::fetchAdd(&count_, 1);
    // A spinning worker takes it, or looks at the count again after it stops spinning.
    if (atomic::load(&spinning_) > before) {
        return;
    }
    if (atomic::load(&sleeping_) != 0) {
        platformWakeOne(&count_);
    }
}

bool Arrivals::take()
{
    if (tryTake()) {
        return true;
    }
    if (atomic::load(&spinning_) < mostSpinning) {
        atomic::fetchAdd(&spinning_, 1);
        const bool taken = spinUntil([&] { return tryTake(); });
        atomic::fetchAdd(&spinning_, static_cast<uint32_t>(-1));
        if (taken) {
            // `add` may have counted on this worker for one that came after its own.
            if (atomic::load(&count_) != 0 && atomic::load(&sleeping_) != 0) {
                platformWakeOne(&count_);
            }
            return true;
        }
    }
    atomic::fetchAdd(&sleeping_, 1);
    bool taken = tryTake();
    if (!taken) {
        platformWaitWhile(&count_, 0, -1);
        taken = tryTake();
    }
    atomic::fetchAdd(&sleeping_, static_cast<uint32_t>(-1));
    return taken;
}

void Arrivals::wakeAll()
{
    platformWakeAll(&count_);
}

}
