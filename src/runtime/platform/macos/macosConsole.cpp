#include "abi.h"
#include "bobRuntime.h"
#include "platform.h"

#include <errno.h>
#include <unistd.h>

// Standard output and error are the bytes as they are: a macOS terminal takes UTF-8.
extern "C" void bobRuntimeWrite(int32_t stream, const uint8_t* bytes, uint64_t count)
{
    const int file = stream == static_cast<int32_t>(bob::abi::StreamId::error) ? STDERR_FILENO : STDOUT_FILENO;
    constexpr uint64_t most = 1 << 30;   // macOS refuses to write over 2 GB at once
    while (bytes != nullptr && count > 0) {
        const ssize_t written = write(file, bytes, count < most ? count : most);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return;
        }
        bytes += written;
        count -= static_cast<uint64_t>(written);
    }
}

namespace bob::runtime {

// Ends every thread at once, without the clean-up of `exit`, which might wait for a lock the program holds.
void platformTrapExit(int32_t)
{
    _exit(abi::trapExitCode);
}

}
