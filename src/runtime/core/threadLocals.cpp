// `@[threadLocal]` variables (docs/semantics.md "Thread-local variables"): each thread's
// values, made on first use and released newest first when the thread ends.
#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "platform.h"
#include "runtimeInternal.h"

using namespace bob::runtime;

namespace bob::runtime {

struct ThreadLocalValue {
    BobThreadLocal* variable;
    ThreadLocalValue* older;
};
static_assert(sizeof(ThreadLocalValue) == 16);   // the value follows, 16-byte aligned

}

namespace {

SpinLock slotLock;
uint32_t lastSlot = 0;
volatile uint32_t holders = 0;

void* const beingMade = reinterpret_cast<void*>(1);
// A `destroy` may use a variable that was already released, which makes it again; past
// this many, they'd go on for ever.
constexpr uint32_t mostRemade = 1000;

[[noreturn]] void trap(bob::abi::TrapReason reason)
{
    bobRuntimeTrap(static_cast<int32_t>(reason));
    for (;;) {
    }
}

void* allocate(uint64_t size)
{
    void* block = platformAllocate(size);
    if (block == nullptr) {
        trap(bob::abi::TrapReason::outOfMemory);
    }
    return block;
}

// The program's end waits for the holders that are counted, and can't for a thread of C's.
bool isCounted(const ThreadState* state)
{
    return state != &mainThreadState && !state->attached;
}

void giveSlot(BobThreadLocal* variable)
{
    LockScope scope(slotLock);
    if (variable->slot == 0) {
        atomic::store(&variable->slot, ++lastSlot);
    }
}

void growTo(ThreadState* state, uint32_t slot)
{
    if (slot < state->localCount) {
        return;
    }
    const uint32_t count = (slot + 16) & ~15u;
    auto* grown = static_cast<void**>(allocate(uint64_t(count) * sizeof(void*)));
    for (uint32_t i = 0; i < state->localCount; ++i) {
        grown[i] = state->locals[i];
    }
    if (state->locals != nullptr) {
        platformFree(state->locals);
    }
    state->locals = grown;
    state->localCount = count;
}

void* makeValue(ThreadState* state, BobThreadLocal* variable)
{
    if (atomic::load(&variable->slot) == 0) {
        giveSlot(variable);
    }
    const uint32_t slot = atomic::load(&variable->slot);
    growTo(state, slot);
    if (state->locals[slot] == beingMade || (state->releasingLocals && ++state->localsRemade > mostRemade)) {
        trap(bob::abi::TrapReason::threadLocalCycle);
    }
    state->locals[slot] = beingMade;
    auto* local = static_cast<ThreadLocalValue*>(allocate(sizeof(ThreadLocalValue) + variable->type->size));
    local->variable = variable;
    variable->make(local + 1);
    if (state->newestLocal == nullptr && !state->releasingLocals && isCounted(state)) {
        atomic::fetchAdd(&holders, 1);
    }
    local->older = state->newestLocal;
    atomic::store(&state->newestLocal, local);
    state->locals[slot] = local + 1;   // making it may have grown the table
    return local + 1;
}

}

namespace bob::runtime {

uint32_t threadLocalHolders()
{
    return atomic::load(&holders);
}

void releaseThreadLocals(ThreadState* state)
{
    if (state->newestLocal == nullptr) {
        return;
    }
    state->releasingLocals = true;
    state->localsRemade = 0;
    while (ThreadLocalValue* local = state->newestLocal) {
        atomic::store(&state->newestLocal, local->older);
        state->locals[local->variable->slot] = nullptr;
        if (local->variable->type->release != nullptr) {
            local->variable->type->release(local + 1);
        }
        platformFree(local);
    }
    platformFree(state->locals);
    state->locals = nullptr;
    state->localCount = 0;
    state->releasingLocals = false;
    if (isCounted(state)) {
        atomic::fetchAdd(&holders, static_cast<uint32_t>(-1));
    }
}

}

extern "C" {

void* bobThreadLocalValue(BobThreadLocal* variable)
{
    ThreadState* state = currentThreadState();
    const uint32_t slot = atomic::load(&variable->slot);
    if (slot != 0 && slot < state->localCount) {
        void* value = state->locals[slot];
        if (value != nullptr && value != beingMade) {
            return value;
        }
    }
    return makeValue(state, variable);
}

void bobThreadLocalsRelease()
{
    releaseThreadLocals(currentThreadState());
}

void bobThreadLocalsForget()
{
    ThreadState* state = currentThreadState();
    state->locals = nullptr;
    state->localCount = 0;
    atomic::store(&state->newestLocal, nullptr);
    state->releasingLocals = false;
}

}
