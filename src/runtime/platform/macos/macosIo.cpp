#include "abi.h"
#include "platform.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

using bob::abi::IoError;

namespace {

void fail(int32_t* error, IoError code)
{
    *error = static_cast<int32_t>(code);
}

// As win64Io.cpp maps Windows' errors, so a program sees the same IoError on both.
void failWithErrno(int32_t* error)
{
    switch (errno) {
    case ENOENT:
    case ENOTDIR:
    case ENAMETOOLONG:
        fail(error, IoError::notFound);
        break;
    case EACCES:
    case EPERM:
    case EROFS:
    case EISDIR:
    case ETXTBSY:   // writing to a program that's running
    case EBADF:     // reading a file opened for writing, or the other way round
        fail(error, IoError::accessDenied);
        break;
    case EEXIST:
        fail(error, IoError::alreadyExists);
        break;
    default:
        fail(error, IoError::other);
        break;
    }
}

// A signal handler (a C library's, say) can interrupt a call before it has done anything: it's made again.
template <typename Call>
auto uninterrupted(const Call& call)
{
    for (;;) {
        const auto result = call();
        if (result >= 0 || errno != EINTR) {
            return result;
        }
    }
}

// A handle is the descriptor + 1, as 0 is a descriptor but not a handle.
int descriptorOf(int64_t handle)
{
    return static_cast<int>(handle - 1);
}

// macOS refuses to read or write over 2 GB at once.
uint64_t atOnce(uint64_t count)
{
    constexpr uint64_t most = 1 << 30;
    return count < most ? count : most;
}

// `path` with its NUL; false when it's too long to be one, or has a NUL inside.
bool pathForC(const uint8_t* path, uint64_t count, char (&out)[PATH_MAX])
{
    if (count >= PATH_MAX) {
        return false;
    }
    for (uint64_t i = 0; i < count; ++i) {
        if (path[i] == 0) {
            return false;
        }
        out[i] = static_cast<char>(path[i]);
    }
    out[count] = '\0';
    return true;
}

bool contains(const char* text, const char* part)
{
    for (; *text != '\0'; ++text) {
        uint64_t i = 0;
        while (part[i] != '\0' && text[i] == part[i]) {
            ++i;
        }
        if (part[i] == '\0') {
            return true;
        }
    }
    return false;
}

int64_t nanosecondsOf(clockid_t clock)
{
    timespec now = {};
    clock_gettime(clock, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
}

}

namespace bob::runtime {

int64_t platformFileOpen(const uint8_t* path, uint64_t pathCount, int32_t mode, int32_t* error)
{
    char name[PATH_MAX];
    if (!pathForC(path, pathCount, name)) {
        fail(error, IoError::notFound);
        return 0;
    }
    // Programs this one starts don't get its files, and opening a terminal doesn't make it the controlling one.
    int flags = O_CLOEXEC | O_NOCTTY;
    switch (static_cast<abi::FileMode>(mode)) {
    case abi::FileMode::read:
        flags |= O_RDONLY;
        break;
    case abi::FileMode::write:
        flags |= O_WRONLY | O_CREAT | O_TRUNC;
        break;
    case abi::FileMode::append:
        flags |= O_WRONLY | O_CREAT | O_APPEND;
        break;
    case abi::FileMode::readWrite:
        flags |= O_RDWR;
        break;
    }
    const int file = uninterrupted([&] { return open(name, flags, 0666); });
    if (file < 0) {
        failWithErrno(error);
        return 0;
    }
    // macOS opens a directory for reading and only then refuses to read it.
    struct stat about;
    if (static_cast<abi::FileMode>(mode) == abi::FileMode::read && fstat(file, &about) == 0 && S_ISDIR(about.st_mode)) {
        close(file);
        fail(error, IoError::accessDenied);
        return 0;
    }
    return static_cast<int64_t>(file) + 1;
}

int64_t platformFileRead(int64_t handle, uint8_t* bytes, uint64_t count, int32_t* error)
{
    const ssize_t got = uninterrupted([&] { return read(descriptorOf(handle), bytes, atOnce(count)); });
    if (got < 0) {
        failWithErrno(error);
        return -1;
    }
    return got;
}

bool platformFileWrite(int64_t handle, const uint8_t* bytes, uint64_t count, int32_t* error)
{
    while (count > 0) {
        const ssize_t written = uninterrupted([&] { return write(descriptorOf(handle), bytes, atOnce(count)); });
        if (written < 0) {
            failWithErrno(error);
            return false;
        }
        if (written == 0) {
            fail(error, IoError::other);
            return false;
        }
        bytes += written;
        count -= static_cast<uint64_t>(written);
    }
    return true;
}

bool platformFileSeek(int64_t handle, int64_t offset, int32_t* error)
{
    if (lseek(descriptorOf(handle), offset, SEEK_SET) < 0) {
        failWithErrno(error);
        return false;
    }
    return true;
}

int64_t platformFileSize(int64_t handle, int32_t* error)
{
    struct stat about;
    if (fstat(descriptorOf(handle), &about) != 0) {
        failWithErrno(error);
        return -1;
    }
    return about.st_size;
}

// Never made again when interrupted: the descriptor may be closed, and be another thread's by now.
void platformFileClose(int64_t handle)
{
    close(descriptorOf(handle));
}

int64_t platformReadInput(uint8_t* bytes, uint64_t count)
{
    const ssize_t got = uninterrupted([&] { return read(STDIN_FILENO, bytes, atOnce(count)); });
    return got > 0 ? got : 0;
}

// `name` in the program's folder, when there is such a file: where Windows looks first for a name without a folder.
bool besideProgram(const char* name, char* path)
{
    const char* program = _dyld_get_image_name(0);
    uint64_t folder = 0;
    for (uint64_t i = 0; program[i] != '\0'; ++i) {
        folder = program[i] == '/' ? i + 1 : folder;
    }
    uint64_t count = 0;
    for (; name[count] != '\0'; ++count) {
        if (name[count] == '/' || folder + count + 1 >= PATH_MAX) {
            return false;
        }
        path[folder + count] = name[count];
    }
    for (uint64_t i = 0; i < folder; ++i) {
        path[i] = program[i];
    }
    path[folder + count] = '\0';
    struct stat about;
    return stat(path, &about) == 0;
}

// Everything it needs is loaded and found now, or it fails now. dyld says why only as text. Answers what a bob library
// registered its classes with (macosImages.cpp).
void* platformLoadLibrary(const uint8_t* path, uint64_t pathCount, int32_t* error)
{
    char name[PATH_MAX];
    if (pathCount == 0 || !pathForC(path, pathCount, name)) {
        fail(error, IoError::notFound);
        return nullptr;
    }
    char beside[PATH_MAX];
    const char* file = besideProgram(name, beside) ? beside : name;
    void* library = dlopen(file, RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
    if (library == nullptr) {
        // It, or a library it needs, is missing or another version. dyld also names places that it tried in vain, so
        // whether the file itself is there is asked apart.
        const char* why = dlerror();
        const bool isMissing = why != nullptr && (contains(why, "ymbol not found") || contains(why, "Library not loaded"));
        struct stat about;
        fail(error, isMissing || stat(file, &about) != 0 ? IoError::notFound : IoError::other);
        return nullptr;
    }
    void* image = dlsym(library, bob::abi::libraryImageSymbol);
    return image != nullptr ? image : library;
}

// The clock that timeouts go by (macosThreads.cpp). Like Linux's, it stands still while the machine sleeps, which
// CLOCK_MONOTONIC doesn't here.
int64_t platformMonotonicNanoseconds()
{
    return nanosecondsOf(CLOCK_UPTIME_RAW);
}

int64_t platformWallNanoseconds()
{
    return nanosecondsOf(CLOCK_REALTIME);
}

}
