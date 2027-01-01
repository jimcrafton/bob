#include "common/stackOverflow.h"

#include "abi.h"
#include "bobRuntime.h"
#include "platform.h"

#include <signal.h>
#include <sys/ucontext.h>

// Linux and macOS (docs/porting.md §2.4, "Stack overflow").

namespace {

// Room for the registers the kernel saves there, about 11 KB with AMX, and for a trap.
constexpr uint64_t signalStackSize = 64 * 1024;
static_assert(signalStackSize % bob::abi::platformPageSize == 0);

alignas(16) uint8_t firstThreadStack[signalStackSize];

bool useSignalStack(void* memory)
{
    stack_t stack = {};
    stack.ss_sp = memory;
    stack.ss_size = signalStackSize;
    return sigaltstack(&stack, nullptr) == 0;
}

uint64_t stackPointer(const void* context)
{
    const auto* interrupted = static_cast<const ucontext_t*>(context);
#ifdef __APPLE__
    return interrupted->uc_mcontext->__ss.__sp;
#else
    return static_cast<uint64_t>(interrupted->uc_mcontext.gregs[REG_RSP]);
#endif
}

// By `kill` or `raise`, not by an instruction. macOS gives both the same code, but one that's sent has no address.
// A fault at address 0 looks like one that's sent there, and ends the program with the same signal.
bool wasSent(const siginfo_t* signal)
{
#ifdef __APPLE__
    return signal->si_addr == nullptr;
#else
    return signal->si_code <= 0;
#endif
}

// Code touches each page of its frame as it takes it, so the page that isn't there is where the stack pointer is.
bool isStackOverflow(const siginfo_t* fault, const void* context)
{
    const uint64_t address = reinterpret_cast<uint64_t>(fault->si_addr);
    const uint64_t stack = stackPointer(context);
    const uint64_t distance = address > stack ? address - stack : stack - address;
    return !wasSent(fault) && distance <= bob::abi::platformPageSize;
}

void onFault(int number, siginfo_t* fault, void* context)
{
    if (isStackOverflow(fault, context)) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::stackOverflow));
    }
    // As without a handler: the same instruction faults again, and a signal that was sent is sent again.
    signal(number, SIG_DFL);
    if (wasSent(fault)) {
        raise(number);
    }
}

}

namespace bob::runtime {

void trapStackOverflows()
{
    if (!useSignalStack(firstThreadStack)) {
        return;
    }
    struct sigaction action = {};
    action.sa_sigaction = onFault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    const int faults[] = {SIGSEGV, SIGBUS};
    for (int number : faults) {
        // A C library that started first may have a handler of its own, as a sanitizer's does.
        struct sigaction present = {};
        if (sigaction(number, nullptr, &present) == 0 && present.sa_handler == SIG_DFL) {
            sigaction(number, &action, nullptr);
        }
    }
}

SignalStack::SignalStack()
{
    memory_ = platformAllocatePages(signalStackSize / abi::platformPageSize);
    if (memory_ != nullptr && !useSignalStack(memory_)) {
        platformFreePages(memory_, signalStackSize / abi::platformPageSize);
        memory_ = nullptr;
    }
}

SignalStack::~SignalStack()
{
    if (memory_ != nullptr) {
        stack_t none = {};
        none.ss_flags = SS_DISABLE;
        none.ss_size = signalStackSize;   // macOS checks it all the same
        sigaltstack(&none, nullptr);
        platformFreePages(memory_, signalStackSize / abi::platformPageSize);
    }
}

}
