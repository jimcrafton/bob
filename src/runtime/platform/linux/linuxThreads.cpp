#include "platform.h"

// Threads. For now there are none (LX-08 brings them, and pthread, into this file): a started task runs in
// place, as in a freestanding program, so nothing ever waits on an event or a semaphore.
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

int64_t platformEventCreate()
{
    return 0;
}

void platformEventSet(int64_t)
{
}

bool platformEventWait(int64_t, int64_t)
{
    return true;
}

void platformEventClose(int64_t)
{
}

uint32_t platformProcessorCount()
{
    return 1;
}

int64_t platformSemaphoreCreate()
{
    return 0;
}

void platformSemaphoreRelease(int64_t)
{
}

void platformSemaphoreWait(int64_t)
{
}

void platformSemaphoreClose(int64_t)
{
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
