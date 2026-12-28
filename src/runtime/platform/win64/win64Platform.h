#pragma once

namespace bob::runtime::win64 {

void consoleInit();
// Before this code is unloaded: closes the handles of `Thread current nativeHandle` and drops what threads
// that C started have, since the callbacks for a thread's end would otherwise run after it's gone.
void forgetThreads();

}
