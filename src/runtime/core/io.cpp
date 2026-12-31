// Console, File and Clock (design §10.3): what generated code calls. The OS work
// is platform.h's; this layer checks arguments, keeps strings valid UTF-8, and
// reports failures as abi::IoError codes through `error` (0 = success).

#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "platform.h"
#include "runtimeInternal.h"
#include "unicode.h"

using bob::abi::IoError;
using namespace bob::runtime;

extern "C" BobClass bobStringClass;

namespace {

void fail(int32_t* error, IoError code)
{
    *error = static_cast<int32_t>(code);
}

const BobElementType byteElement = {1, nullptr, nullptr, 0, 0, nullptr, nullptr};

uint8_t* arrayData(void* array)
{
    return static_cast<uint8_t*>(array) + bob::abi::arrayDataOffset;
}

// Standard input is read in chunks; readLine takes lines out of this buffer.
uint8_t input[4096];
uint64_t inputStart = 0;
uint64_t inputEnd = 0;

bool fillInput()
{
    int64_t n = platformReadInput(input, sizeof(input));
    inputStart = 0;
    inputEnd = n > 0 ? static_cast<uint64_t>(n) : 0;
    return inputEnd > 0;
}

}

extern "C" {

void bobConsoleWrite(int32_t stream, const BobStr* text, int32_t newline)
{
    bobRuntimeWrite(stream, stringBytes(text), stringCount(text));
    if (newline != 0) {
        const uint8_t end = '\n';
        bobRuntimeWrite(stream, &end, 1);
    }
}

// One line of standard input without its "\n" or "\r\n"; invalid UTF-8 becomes
// U+FFFD. `ok` is 0 at the end of the input.
void bobConsoleReadLine(int32_t* ok, BobStr* out)
{
    uint8_t* line = nullptr;
    uint64_t count = 0;
    uint64_t room = 0;
    bool any = false;
    for (;;) {
        if (inputStart == inputEnd && !fillInput()) {
            break;
        }
        any = true;
        uint64_t end = inputStart;
        while (end < inputEnd && input[end] != '\n') {
            ++end;
        }
        uint64_t take = end - inputStart;
        if (count + take > room) {
            uint64_t grown = (count + take) * 2 + 64;
            line = static_cast<uint8_t*>(line == nullptr ? platformAllocate(grown) : platformReallocate(line, grown));
            if (line == nullptr) {
                bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
            }
            room = grown;
        }
        copyBytes(line + count, input + inputStart, take);
        count += take;
        inputStart = end;
        if (end < inputEnd) {
            ++inputStart;
            break;
        }
    }
    *ok = any ? 1 : 0;
    if (count > 0 && line[count - 1] == '\r') {
        --count;
    }
    stringFromBytesLossy(line, count, out);
    if (line != nullptr) {
        platformFree(line);
    }
}

int64_t bobFileOpen(const BobStr* path, int32_t mode, int32_t* error)
{
    if (stringCount(path) == 0) {
        fail(error, IoError::notFound);
        return 0;
    }
    return platformFileOpen(stringBytes(path), stringCount(path), mode, error);
}

void bobFileClose(int64_t handle)
{
    if (handle != 0) {
        platformFileClose(handle);
    }
}

int64_t bobFileRead(int64_t handle, uint8_t* bytes, uint64_t count, int32_t* error)
{
    if (handle == 0) {
        fail(error, IoError::closed);
        return -1;
    }
    return count == 0 ? 0 : platformFileRead(handle, bytes, count, error);
}

void bobFileWrite(int64_t handle, const uint8_t* bytes, uint64_t count, int32_t* error)
{
    if (handle == 0) {
        fail(error, IoError::closed);
        return;
    }
    if (count > 0) {
        platformFileWrite(handle, bytes, count, error);
    }
}

void bobFileSeek(int64_t handle, int64_t offset, int32_t* error)
{
    if (handle == 0) {
        fail(error, IoError::closed);
        return;
    }
    if (offset < 0) {
        fail(error, IoError::other);
        return;
    }
    platformFileSeek(handle, offset, error);
}

int64_t bobFileSize(int64_t handle, int32_t* error)
{
    if (handle == 0) {
        fail(error, IoError::closed);
        return -1;
    }
    return platformFileSize(handle, error);
}

}

namespace {

// For a file that says it has no bytes: an empty one, but also those Linux makes up as they're read (/proc),
// pipes and devices. Reads to the end, then as readWhole.
template <typename Allocate>
int64_t readToEnd(int64_t handle, int32_t* error, const Allocate& allocate)
{
    uint8_t start[512];
    uint8_t* bytes = start;
    uint64_t room = sizeof(start);
    uint64_t got = 0;
    int64_t n = 0;
    while ((n = platformFileRead(handle, bytes + got, room - got, error)) > 0) {
        got += static_cast<uint64_t>(n);
        if (got < room) {
            continue;
        }
        uint8_t* grown = static_cast<uint8_t*>(bytes == start ? platformAllocate(room * 8) : platformReallocate(bytes, room * 2));
        if (grown == nullptr) {
            bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
        }
        if (bytes == start) {
            copyBytes(grown, start, got);
            room *= 8;
        } else {
            room *= 2;
        }
        bytes = grown;
    }
    if (n == 0 && got > 0) {
        copyBytes(allocate(got), bytes, got);
    }
    if (bytes != start) {
        platformFree(bytes);
    }
    return n < 0 ? -1 : static_cast<int64_t>(got);
}

// The whole file into what `allocate` gives for a number of bytes, if there are any; the bytes read, or -1.
template <typename Allocate>
int64_t readWhole(const BobStr* path, int32_t* error, const Allocate& allocate)
{
    int64_t handle = bobFileOpen(path, static_cast<int32_t>(bob::abi::FileMode::read), error);
    if (handle == 0) {
        return -1;
    }
    int64_t size = platformFileSize(handle, error);
    if (size < 0) {
        platformFileClose(handle);
        return -1;
    }
    if (size == 0) {
        const int64_t all = readToEnd(handle, error, allocate);
        platformFileClose(handle);
        return all;
    }
    uint64_t room = static_cast<uint64_t>(size);
    uint8_t* data = allocate(room);
    uint64_t got = 0;
    while (got < room) {
        int64_t n = platformFileRead(handle, data + got, room - got, error);
        if (n < 0) {
            platformFileClose(handle);
            return -1;
        }
        if (n == 0) {
            break;
        }
        got += static_cast<uint64_t>(n);
    }
    platformFileClose(handle);
    return static_cast<int64_t>(got);
}

}

extern "C" {

// The whole file as a string, checked UTF-8. Empty files and failures give the
// empty string, failures with `error` set.
void bobFileReadText(const BobStr* path, int32_t* error, BobStr* out)
{
    BobString* buffer = nullptr;
    int64_t got = readWhole(path, error, [&](uint64_t room) {
        buffer = static_cast<BobString*>(bobAllocBuffer(&bobStringClass, bob::abi::stringBytesOffset + room));
        return buffer->bytes;
    });
    *out = BobStr{nullptr, 0};
    if (got <= 0 || !bob::unicode::isValidUtf8(buffer->bytes, static_cast<uint64_t>(got))) {
        if (got > 0) {
            fail(error, IoError::invalidUtf8);
        }
        bobRelease(buffer);
        return;
    }
    if (static_cast<uint64_t>(got) <= bobStringInlineCapacity) {
        bobStringFromBytes(buffer->bytes, static_cast<uint64_t>(got), out);
        bobRelease(buffer);
        return;
    }
    buffer->byteCount = static_cast<uint64_t>(got);
    *out = BobStr{buffer, static_cast<uint64_t>(got)};
}

// The whole file as an `array of: uint8`; empty (null) for an empty file or a failure.
void* bobFileReadBytes(const BobStr* path, int32_t* error)
{
    void* array = nullptr;
    int64_t got = readWhole(path, error, [&](uint64_t room) {
        array = bobArrayNew(&byteElement, room);
        return arrayData(array);
    });
    if (got <= 0) {
        bobRelease(array);
        return nullptr;
    }
    static_cast<BobArray*>(array)->count = static_cast<uint64_t>(got);
    return array;
}

// Creates or truncates `path` and writes the bytes.
void bobFileWriteAll(const BobStr* path, const uint8_t* bytes, uint64_t count, int32_t* error)
{
    int64_t handle = bobFileOpen(path, static_cast<int32_t>(bob::abi::FileMode::write), error);
    if (handle == 0) {
        return;
    }
    if (count > 0) {
        platformFileWrite(handle, bytes, count, error);
    }
    platformFileClose(handle);
}

int64_t bobClockNanoseconds()
{
    return platformMonotonicNanoseconds();
}

int64_t bobClockWallNanoseconds()
{
    return platformWallNanoseconds();
}

}
