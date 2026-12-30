// Strings across the C boundary (design §6.9 step 2). Going to C, a string becomes a
// NUL-terminated copy in the caller's buffer when it fits, else on the heap; coming
// back, C's bytes or UTF-16 units become a string, anything ill-formed U+FFFD.

#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "platform.h"
#include "runtimeInternal.h"

using namespace bob::runtime;

namespace {

void trap(bob::abi::TrapReason reason)
{
    bobRuntimeTrap(static_cast<int32_t>(reason));
}

// C would stop at an embedded NUL, so the string it saw would silently be shorter.
void requireNoNul(const uint8_t* bytes, uint64_t count)
{
    for (uint64_t i = 0; i < count; ++i) {
        if (bytes[i] == 0) {
            trap(bob::abi::TrapReason::nulInCString);
        }
    }
}

void* temporary(void* buffer, uint64_t capacity, uint64_t needed, uint64_t unitSize)
{
    if (needed <= capacity) {
        return buffer;
    }
    void* block = platformAllocate(needed * unitSize);
    if (block == nullptr) {
        trap(bob::abi::TrapReason::outOfMemory);
    }
    return block;
}

// A bob string is valid UTF-8, so decoding needs no checks.
uint32_t decode(const uint8_t* bytes, uint64_t& i)
{
    uint8_t lead = bytes[i];
    if (lead < 0x80) {
        ++i;
        return lead;
    }
    uint32_t length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
    uint32_t value = lead & (0x7F >> length);
    for (uint32_t k = 1; k < length; ++k) {
        value = (value << 6) | (bytes[i + k] & 0x3F);
    }
    i += length;
    return value;
}

uint64_t utf8Length(uint32_t codepoint)
{
    return codepoint < 0x80 ? 1 : codepoint < 0x800 ? 2 : codepoint < 0x10000 ? 3 : 4;
}

uint8_t* encode(uint8_t* out, uint32_t codepoint)
{
    if (codepoint < 0x80) {
        *out++ = static_cast<uint8_t>(codepoint);
    }
    else if (codepoint < 0x800) {
        *out++ = static_cast<uint8_t>(0xC0 | (codepoint >> 6));
        *out++ = static_cast<uint8_t>(0x80 | (codepoint & 0x3F));
    }
    else if (codepoint < 0x10000) {
        *out++ = static_cast<uint8_t>(0xE0 | (codepoint >> 12));
        *out++ = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3F));
        *out++ = static_cast<uint8_t>(0x80 | (codepoint & 0x3F));
    }
    else {
        *out++ = static_cast<uint8_t>(0xF0 | (codepoint >> 18));
        *out++ = static_cast<uint8_t>(0x80 | ((codepoint >> 12) & 0x3F));
        *out++ = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3F));
        *out++ = static_cast<uint8_t>(0x80 | (codepoint & 0x3F));
    }
    return out;
}

// The string and a NUL; the caller has made room.
void writeUtf16(const uint8_t* bytes, uint64_t count, uint16_t* next)
{
    for (uint64_t i = 0; i < count;) {
        uint32_t codepoint = decode(bytes, i);
        if (codepoint >= 0x10000) {
            codepoint -= 0x10000;
            *next++ = static_cast<uint16_t>(0xD800 + (codepoint >> 10));
            *next++ = static_cast<uint16_t>(0xDC00 + (codepoint & 0x3FF));
        }
        else {
            *next++ = static_cast<uint16_t>(codepoint);
        }
    }
    *next = 0;
}

// The code point at units[i], an unpaired surrogate as U+FFFD.
uint32_t decodeUtf16(const uint16_t* units, uint64_t count, uint64_t& i)
{
    uint32_t unit = units[i++];
    if (unit >= 0xD800 && unit <= 0xDBFF) {
        if (i < count && units[i] >= 0xDC00 && units[i] <= 0xDFFF) {
            uint32_t low = units[i++];
            return 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
        }
        return 0xFFFD;
    }
    if (unit >= 0xDC00 && unit <= 0xDFFF) {
        return 0xFFFD;
    }
    return unit;
}

}

extern "C" {

int64_t bobStringUtf16Count(const BobStr* s)
{
    const uint8_t* bytes = stringBytes(s);
    uint64_t count = stringCount(s);
    int64_t units = 0;
    for (uint64_t i = 0; i < count; ++i) {
        uint8_t b = bytes[i];
        units += (b & 0xC0) == 0x80 ? 0 : b >= 0xF0 ? 2 : 1;
    }
    return units;
}

uint8_t* bobStringToCUtf8(const BobStr* s, uint8_t* buffer, uint64_t capacity)
{
    const uint8_t* bytes = stringBytes(s);
    uint64_t count = stringCount(s);
    requireNoNul(bytes, count);
    auto* out = static_cast<uint8_t*>(temporary(buffer, capacity, count + 1, 1));
    copyBytes(out, bytes, count);
    out[count] = 0;
    return out;
}

uint16_t* bobStringToCUtf16(const BobStr* s, uint16_t* buffer, uint64_t capacity)
{
    const uint8_t* bytes = stringBytes(s);
    uint64_t count = stringCount(s);
    requireNoNul(bytes, count);
    uint64_t units = static_cast<uint64_t>(bobStringUtf16Count(s));
    auto* out = static_cast<uint16_t*>(temporary(buffer, capacity, units + 1, 2));
    writeUtf16(bytes, count, out);
    return out;
}

int64_t bobStringUtf16Into(const BobStr* s, uint16_t* buffer, int64_t capacity)
{
    const uint8_t* bytes = stringBytes(s);
    uint64_t count = stringCount(s);
    requireNoNul(bytes, count);
    int64_t units = bobStringUtf16Count(s);
    if (units >= capacity) {
        trap(bob::abi::TrapReason::bufferTooSmall);
    }
    writeUtf16(bytes, count, buffer);
    return units;
}

void bobCStringFree(void* converted, void* buffer)
{
    if (converted != nullptr && converted != buffer) {
        platformFree(converted);
    }
}

void bobStringFromCString(const uint8_t* bytes, int64_t count, BobStr* out)
{
    uint64_t length = 0;
    if (count < 0) {
        while (bytes[length] != 0) {
            ++length;
        }
    }
    else {
        length = static_cast<uint64_t>(count);
    }
    stringFromBytesLossy(bytes, length, out);
}

void bobStringFromUtf16(const uint16_t* units, int64_t count, BobStr* out)
{
    uint64_t length = 0;
    if (count < 0) {
        while (units[length] != 0) {
            ++length;
        }
    }
    else {
        length = static_cast<uint64_t>(count);
    }
    uint64_t bytes = 0;
    for (uint64_t i = 0; i < length;) {
        bytes += utf8Length(decodeUtf16(units, length, i));
    }
    uint8_t* next = newString(out, bytes);
    for (uint64_t i = 0; i < length;) {
        next = encode(next, decodeUtf16(units, length, i));
    }
}

}
