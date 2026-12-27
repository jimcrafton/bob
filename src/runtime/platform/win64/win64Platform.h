#pragma once

namespace bob::runtime::win64 {

void consoleInit();
// Before this code is unloaded: closes the handles of `Thread current nativeHandle`, whose
// callback would otherwise run after it's gone.
void forgetThreadHandles();

}
