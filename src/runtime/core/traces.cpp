// Error-return traces (design §5.6 item 4): where a failure started and the
// sends it passed through, recorded in a fixed buffer per thread so nothing is
// allocated. The compiler emits the calls when --error-traces is on.

#include "abi.h"
#include "bobRuntime.h"
#include "platform.h"
#include "runtimeInternal.h"

using namespace bob::runtime;

namespace {

void write(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text), length);
}

void writeString(const BobStr& string)
{
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), stringBytes(&string), stringCount(&string));
}

void writeNumber(uint32_t value)
{
    char digits[12];
    int count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    char text[12];
    for (int i = 0; i < count; ++i) {
        text[i] = digits[count - 1 - i];
    }
    text[count] = '\0';
    write(text);
}

const char* kindText(int32_t kind)
{
    switch (static_cast<bob::abi::TraceKind>(kind)) {
    case bob::abi::TraceKind::fails:
        return "fails";
    case bob::abi::TraceKind::passesOn:
        return "passes it on";
    case bob::abi::TraceKind::caught:
        return "caught";
    }
    return "?";
}

void push(BobTrace* trace, const TraceSite* site)
{
    if (trace->count < traceCapacity) {
        trace->steps[trace->count++] = site;
    }
    else {
        ++trace->dropped;
    }
}

}

extern "C" {

// A failure starts: a new trace.
void bobTraceFail(const void* site)
{
    BobTrace* trace = currentTrace();
    trace->count = 0;
    trace->dropped = 0;
    push(trace, static_cast<const TraceSite*>(site));
}

void bobTraceStep(const void* site)
{
    push(currentTrace(), static_cast<const TraceSite*>(site));
}

uint32_t bobTraceCount()
{
    return currentTrace()->count;
}

const void* bobTraceAt(uint32_t index)
{
    return currentTrace()->steps[index];
}

// `Console writeTrace`; `enabled` is whether the unit that wrote it records traces.
void bobTraceWrite(int32_t enabled)
{
    if (enabled == 0) {
        write("bob: error traces are off in this build (compile with --error-traces=on)\n");
        return;
    }
    BobTrace* trace = currentTrace();
    if (trace->count == 0) {
        write("bob: no error trace (nothing has failed on this thread)\n");
        return;
    }
    write("bob: error trace, oldest first:\n");
    for (uint32_t i = 0; i < trace->count; ++i) {
        const TraceSite* site = trace->steps[i];
        write("  ");
        writeString(site->file);
        write(":");
        writeNumber(static_cast<uint32_t>(site->line));
        write(":");
        writeNumber(static_cast<uint32_t>(site->column));
        write(" in '");
        writeString(site->message);
        write("': ");
        write(kindText(site->kind));
        write("\n");
    }
    if (trace->dropped != 0) {
        write("  ... and ");
        writeNumber(trace->dropped);
        write(" more steps (the trace keeps the first ");
        writeNumber(traceCapacity);
        write(")\n");
    }
}

}
