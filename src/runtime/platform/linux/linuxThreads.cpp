#include "platform.h"

// Threads. For now there are none (LX-08 brings them, and pthread, into this file): a started task runs in
// place, as in a freestanding program, so nothing ever sleeps.
namespace bob::runtime {

ThreadStart platformThreadStart(void (*)(void*), void*, const ThreadOptions*, int64_t*)
{
    return ThreadStart::none;
}

int64_t platformThreadHandle()
{
    return 0;
}

int64_t platformThreadHandleDuplicate(int64_t)
{
    return 0;
}

void platformThreadHandleClose(int64_t)
{
}

// COM is Windows'.
bool platformApartmentOpen(int32_t)
{
    return false;
}

void platformApartmentClose()
{
}

void platformWaitWhile(const volatile uint32_t*, uint32_t, int64_t)
{
}

void platformWakeOne(const volatile uint32_t*)
{
}

void platformWakeAll(const volatile uint32_t*)
{
}

uint32_t platformProcessorCount()
{
    return 1;
}

namespace {

void* threadValue = nullptr;

}

void* platformThreadValue()
{
    return threadValue;
}

void platformSetThreadValue(void* value)
{
    threadValue = value;
}

bool platformThreadHasValue()
{
    return true;
}

const bool platformHasThreads = false;

void* platformThreadRoom(uint64_t, bool (*)(void*))
{
    return nullptr;
}

uint64_t platformCurrentThread()
{
    return 1;
}

uint64_t platformThreadNumber()
{
    return 1;
}

}
