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

namespace {

void fail(int32_t* error, IoError code)
{
    *error = static_cast<int32_t>(code);
}

const BobElementType byteElement = {1, nullptr, nullptr, 0, 0};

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

void bobConsoleWrite(int32_t stream, void* text, int32_t newline)
{
    bobRuntimeWrite(stream, stringBytes(text), stringCount(text));
    if (newline != 0) {
        const uint8_t end = '\n';
        bobRuntimeWrite(stream, &end, 1);
    }
}

// One line of standard input without its "\n" or "\r\n"; invalid UTF-8 becomes
// U+FFFD. `ok` is 0 at the end of the input.
void* bobConsoleReadLine(int32_t* ok)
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
    void* result = count > 0 ? stringFromBytesLossy(line, count) : nullptr;
    if (line != nullptr) {
        platformFree(line);
    }
    return result;
}

int64_t bobFileOpen(void* path, int32_t mode, int32_t* error)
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

// The whole file as a string (`asText`, checked UTF-8) or an `array of: uint8`.
// Empty files give null, the empty value; failures give null with `error` set.
void* bobFileReadAll(void* path, int32_t asText, int32_t* error)
{
    int64_t handle = bobFileOpen(path, static_cast<int32_t>(bob::abi::FileMode::read), error);
    if (handle == 0) {
        return nullptr;
    }
    int64_t size = platformFileSize(handle, error);
    if (size < 0) {
        platformFileClose(handle);
        return nullptr;
    }
    uint64_t room = static_cast<uint64_t>(size);
    void* result = nullptr;
    uint8_t* data = nullptr;
    if (room > 0) {
        if (asText != 0) {
            BobString* text = newString(room);
            result = text;
            data = text->bytes;
        }
        else {
            result = bobArrayNew(&byteElement, room);
            data = arrayData(result);
        }
    }
    uint64_t got = 0;
    while (got < room) {
        int64_t n = platformFileRead(handle, data + got, room - got, error);
        if (n < 0) {
            platformFileClose(handle);
            bobRelease(result);
            return nullptr;
        }
        if (n == 0) {
            break;
        }
        got += static_cast<uint64_t>(n);
    }
    platformFileClose(handle);
    if (result == nullptr) {
        return nullptr;
    }
    if (asText != 0) {
        auto* text = static_cast<BobString*>(result);
        text->byteCount = got;
        if (got == 0 || !bob::unicode::isValidUtf8(text->bytes, got)) {
            bobRelease(text);
            if (got != 0) {
                fail(error, IoError::invalidUtf8);
            }
            return nullptr;
        }
        return text;
    }
    auto* array = static_cast<BobArray*>(result);
    array->count = got;
    if (got == 0) {
        bobRelease(array);
        return nullptr;
    }
    return array;
}

// Creates or truncates `path` and writes the bytes.
void bobFileWriteAll(void* path, const uint8_t* bytes, uint64_t count, int32_t* error)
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
