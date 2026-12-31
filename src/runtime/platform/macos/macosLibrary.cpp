#include <dlfcn.h>

extern "C" void bobStartHashes();

// Keeps the library that `address` is in loaded for good. macOS calls a function of the runtime as a thread ends, and
// `dlclose` would take it away, with the bob threads still running and the classes of objects still in use.
extern "C" void bobKeepLibrary(const void* address)
{
    Dl_info library;
    if (dladdr(address, &library) != 0) {
        dlopen(library.dli_fname, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE);
    }
}

// In a library with the runtime inside (`bobc --dll`), which the linker is told to put this in, and libbobrt.dylib.
extern "C" __attribute__((constructor)) void bobLibraryStart()
{
    bobKeepLibrary(reinterpret_cast<const void*>(&bobLibraryStart));
    bobStartHashes();
}
