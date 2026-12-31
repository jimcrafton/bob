#include "bobRuntime.h"

extern "C" void bobKeepLibrary(const void* address);

// Only in libbobrt.dylib. Each image that shares it calls this first: a program from its `main`, a bob library from a
// constructor, when it's loaded. `library` is what `Library load:` answers for it (platformLoadLibrary), null for a
// program.
extern "C" void bobStartImage(const BobClassLink* firstLink, const BobClassLink* lastLink, const BobClass* const* first, const BobClass* const* last,
                              const void* library)
{
    bobLinkClasses(firstLink, lastLink);
    bobRegisterClasses(first, last, library);
    if (library != nullptr) {
        bobKeepLibrary(library);
    }
}
