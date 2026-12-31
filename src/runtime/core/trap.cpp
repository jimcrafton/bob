#include "abi.h"
#include "bobRuntime.h"
#include "platform.h"


namespace {

void writeError(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text), length);
}

}

// In the order of abi::TrapReason.
extern "C" const char* const bobTrapReasonText[] = {
    "unknown trap",
    "integer overflow",
    "division by zero",
    "conversion out of range",
    "shift amount out of range",
    "unreachable code reached",
    "value out of range",
    "no next or previous member",
    "index out of range",
    "key not found",
    "invalid UTF-8",
    "out of memory",
    "message not understood",
    "unowned reference to a destroyed object",
    "reflection mismatch",
    "invalid pointer (null or misaligned)",
    "a message re-entered a @[shareable] object",
    "waited for a task queued behind the waiting message",
    "waited for a task queued behind the waiting task on a one-thread pool",
    "copied a @[shareable] object whose field a copy would share",
    "took a lock the thread already holds",
    "waited with no other task running to wake it",
    "bound a second object to an interrupt handler",
    "called a C function that only the final program links in",
    "a message sent through perform: failed",
    "a contract failed",
    "a string passed to C contains a NUL",
    "copied an object whose class has a 'destroy'",
    "a 'do:' ran a for loop's body after the loop stopped",
    "a string doesn't fit the buffer it's written into",
    "couldn't start a thread",
    "no native thread handle",
    "a @[threadLocal] variable needs itself to be made, or is made again each time its thread releases it",
    "work for an executor that isn't running",
    "an executor was run twice at the same time",
    "changed an array while it was being sorted",
    "stack overflow",
};
extern "C" const int32_t bobTrapReasonCount = sizeof(bobTrapReasonText) / sizeof(bobTrapReasonText[0]);
static_assert(sizeof(bobTrapReasonText) / sizeof(bobTrapReasonText[0]) == bob::abi::trapReasonCount);

// `bob: precondition failed in 'Robot move:': steps <= self remaining (robot.bob:12:9)`.
extern "C" void bobContractFailed(int32_t part, const char* message, const char* text, const char* file, int32_t line, int32_t column)
{
    auto writeNumber = [](int32_t value) {
        char digits[12];
        int count = 0;
        uint32_t rest = value < 0 ? 0u : static_cast<uint32_t>(value);
        do {
            digits[count++] = static_cast<char>('0' + rest % 10);
            rest /= 10;
        } while (rest != 0);
        char out[12];
        for (int i = 0; i < count; ++i) {
            out[i] = digits[count - 1 - i];
        }
        out[count] = '\0';
        writeError(out);
    };
    writeError(part == static_cast<int32_t>(bob::abi::ContractPart::pre)    ? "bob: precondition failed in '"
               : part == static_cast<int32_t>(bob::abi::ContractPart::post) ? "bob: postcondition failed in '"
                                                                            : "bob: check failed in '");
    writeError(message);
    writeError("': ");
    writeError(text);
    writeError(" (");
    writeError(file);
    writeError(":");
    writeNumber(line);
    writeError(":");
    writeNumber(column);
    writeError(")\n");
    bob::runtime::platformTrapExit(static_cast<int32_t>(bob::abi::TrapReason::contractFailed));
}

extern "C" void bobRuntimeTrap(int32_t reason)
{
    writeError("bob: runtime trap: ");
    writeError(bobTrapReasonText[reason > 0 && reason < bobTrapReasonCount ? reason : 0]);
    writeError("\n");
    bob::runtime::platformTrapExit(reason);
}
