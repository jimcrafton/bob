// Three libraries for `platformLoadLibrary` (CMakeLists.txt): one that loads, one that needs a function nobody
// has, and one that needs a library that isn't there.
#include <unistd.h>

#if defined(NEEDS_FUNCTION) || defined(NEEDS_LIBRARY)

extern "C" void bobTestElsewhere();

extern "C" void bobTestPlugin()
{
    bobTestElsewhere();
}

#elif defined(ELSEWHERE)

extern "C" void bobTestElsewhere()
{
}

#else

__attribute__((constructor)) static void loaded()
{
    [[maybe_unused]] const ssize_t written = write(STDOUT_FILENO, "plugin loaded\n", 14);
}

#endif
