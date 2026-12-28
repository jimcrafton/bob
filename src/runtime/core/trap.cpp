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

const char* reasonText(int32_t reason)
{
    switch (static_cast<bob::abi::TrapReason>(reason)) {
    case bob::abi::TrapReason::integerOverflow:
        return "integer overflow";
    case bob::abi::TrapReason::divideByZero:
        return "division by zero";
    case bob::abi::TrapReason::conversionOutOfRange:
        return "conversion out of range";
    case bob::abi::TrapReason::shiftOutOfRange:
        return "shift amount out of range";
    case bob::abi::TrapReason::unreachable:
        return "unreachable code reached";
    case bob::abi::TrapReason::valueOutOfRange:
        return "value out of range";
    case bob::abi::TrapReason::ordinalOutOfRange:
        return "no next or previous member";
    case bob::abi::TrapReason::indexOutOfRange:
        return "index out of range";
    case bob::abi::TrapReason::keyNotFound:
        return "key not found";
    case bob::abi::TrapReason::invalidUtf8:
        return "invalid UTF-8";
    case bob::abi::TrapReason::outOfMemory:
        return "out of memory";
    case bob::abi::TrapReason::doesNotUnderstand:
        return "message not understood";
    case bob::abi::TrapReason::unownedDestroyed:
        return "unowned reference to a destroyed object";
    case bob::abi::TrapReason::reflectionMismatch:
        return "reflection mismatch";
    case bob::abi::TrapReason::invalidPointer:
        return "invalid pointer (null or misaligned)";
    case bob::abi::TrapReason::shareableReentry:
        return "a message re-entered a @[shareable] object";
    case bob::abi::TrapReason::waitOnOwnQueue:
        return "waited for a task queued behind the waiting message";
    case bob::abi::TrapReason::waitOnOwnPool:
        return "waited for a task queued behind the waiting task on a one-thread pool";
    case bob::abi::TrapReason::shareableCopy:
        return "copied a @[shareable] object whose field a copy would share";
    case bob::abi::TrapReason::lockReentry:
        return "took a lock the thread already holds";
    case bob::abi::TrapReason::waitAlone:
        return "waited with no other task running to wake it";
    case bob::abi::TrapReason::interruptBound:
        return "bound a second object to an interrupt handler";
    case bob::abi::TrapReason::linkedLater:
        return "called a C function that only the final program links in";
    case bob::abi::TrapReason::unhandledFailure:
        return "a message sent through perform: failed";
    case bob::abi::TrapReason::contractFailed:
        return "a contract failed";
    case bob::abi::TrapReason::nulInCString:
        return "a string passed to C contains a NUL";
    case bob::abi::TrapReason::destroyCopy:
        return "copied an object whose class has a 'destroy'";
    case bob::abi::TrapReason::loopBodyAfterStop:
        return "a 'do:' ran a for loop's body after the loop stopped";
    case bob::abi::TrapReason::bufferTooSmall:
        return "a string doesn't fit the buffer it's written into";
    case bob::abi::TrapReason::threadNotStarted:
        return "couldn't start a thread";
    case bob::abi::TrapReason::noThreadHandle:
        return "no native thread handle";
    case bob::abi::TrapReason::threadLocalCycle:
        return "a @[threadLocal] variable needs itself to be made, or is made again each time its thread releases it";
    case bob::abi::TrapReason::executorNotRunning:
        return "work for an executor that isn't running";
    case bob::abi::TrapReason::executorBusy:
        return "an executor was run twice at the same time";
    }
    return "unknown trap";
}

}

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
    writeError(reasonText(reason));
    writeError("\n");
    bob::runtime::platformTrapExit(reason);
}
