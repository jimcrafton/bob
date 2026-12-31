#pragma once

namespace bob::runtime::win64 {

void consoleInit();
// After consoleInit. Only the first call does anything: a program and the bobrt.dll it shares both call it, and
// tables may exist by the second.
void hashSeedInit();
// Before this code is unloaded: closes the handles of `Thread current nativeHandle` and drops what threads
// that C started have, since the callbacks for a thread's end would otherwise run after it's gone.
void forgetThreads();
// The very end of the calling thread, after the callbacks for its fiber-local storage: cleans up again when one
// of a C library's called bob, which registered the thread anew. Called by the image's entry or TLS callback.
void endThread();

}
