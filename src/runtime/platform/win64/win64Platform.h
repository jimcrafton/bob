#pragma once

namespace bob::runtime::win64 {

void consoleInit();
// Before this code is unloaded: closes the handles of `Thread current nativeHandle` and drops what threads
// that C started have, since the callbacks for a thread's end would otherwise run after it's gone.
void forgetThreads();
// The very end of the calling thread, after the callbacks for its fiber-local storage: cleans up again when one
// of a C library's called bob, which registered the thread anew. Called by the image's entry or TLS callback.
void endThread();

}
