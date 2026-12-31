#pragma once

#include <stdint.h>

namespace bob::runtime {

// For a program, once, as it starts and on its first thread: running out of stack is a trap from here on. Not for a
// library, as signals belong to the program that loads it.
void trapStackOverflows();

// The stack that signal handlers run on, for a thread that bob starts: one that has run out of its own has none left
// for them. Without memory for it the thread runs all the same, and an overflow ends the program with the signal.
class SignalStack {
public:
    SignalStack();
    ~SignalStack();
    SignalStack(const SignalStack&) = delete;
    SignalStack& operator=(const SignalStack&) = delete;

private:
    void* memory_ = nullptr;
};

}
