#include "runtimeInternal.h"

#include <stdlib.h>

namespace {

bool started = false;

}

// A program's start calls it, and so does each library with a runtime inside as it's loaded (macosLibrary.cpp).
extern "C" void bobStartHashes()
{
    if (started) {
        return;
    }
    started = true;
    const char* value = getenv("BOB_HASH_SEED");
    uint64_t length = 0;
    while (value != nullptr && value[length] != '\0') {
        ++length;
    }
    uint64_t random = 0;
    arc4random_buf(&random, sizeof(random));
    bob::runtime::startHashes(reinterpret_cast<const uint8_t*>(value), length, random);
}
