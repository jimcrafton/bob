#include "abi.h"
#include "platform.h"

#include <Windows.h>

using bob::abi::IoError;

namespace {

void fail(int32_t* error, IoError code)
{
    *error = static_cast<int32_t>(code);
}

void failWithLastError(int32_t* error)
{
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        fail(error, IoError::notFound);
        break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_WRITE_PROTECT:
        fail(error, IoError::accessDenied);
        break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        fail(error, IoError::alreadyExists);
        break;
    default:
        fail(error, IoError::other);
        break;
    }
}

HANDLE handleOf(int64_t handle)
{
    return reinterpret_cast<HANDLE>(handle);
}

constexpr DWORD largestTransfer = 0x40000000u;

bool isBareName(const wchar_t* path)
{
    for (; *path != 0; ++path) {
        if (*path == L'\\' || *path == L'/' || *path == L':') {
            return false;
        }
    }
    return true;
}

}

namespace bob::runtime {

int64_t platformFileOpen(const uint8_t* path, uint64_t pathCount, int32_t mode, int32_t* error)
{
    if (pathCount > 32767) {
        fail(error, IoError::notFound);
        return 0;
    }
    wchar_t stackPath[MAX_PATH + 1];
    int wideCount = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(path), static_cast<int>(pathCount), nullptr, 0);
    if (wideCount <= 0) {
        fail(error, IoError::notFound);
        return 0;
    }
    wchar_t* wide = wideCount < MAX_PATH ? stackPath : static_cast<wchar_t*>(platformAllocate((static_cast<uint64_t>(wideCount) + 1) * sizeof(wchar_t)));
    if (wide == nullptr) {
        fail(error, IoError::other);
        return 0;
    }
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(path), static_cast<int>(pathCount), wide, wideCount);
    wide[wideCount] = 0;

    DWORD access = GENERIC_READ;
    DWORD share = FILE_SHARE_READ;
    DWORD disposition = OPEN_EXISTING;
    switch (static_cast<abi::FileMode>(mode)) {
    case abi::FileMode::read:
        break;
    case abi::FileMode::write:
        access = GENERIC_WRITE;
        disposition = CREATE_ALWAYS;
        break;
    case abi::FileMode::append:
        access = FILE_APPEND_DATA;
        disposition = OPEN_ALWAYS;
        break;
    case abi::FileMode::readWrite:
        access = GENERIC_READ | GENERIC_WRITE;
        break;
    }
    HANDLE handle = CreateFileW(wide, access, share, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        failWithLastError(error);
    }
    if (wide != stackPath) {
        platformFree(wide);
    }
    return handle == INVALID_HANDLE_VALUE ? 0 : reinterpret_cast<int64_t>(handle);
}

int64_t platformFileRead(int64_t handle, uint8_t* bytes, uint64_t count, int32_t* error)
{
    DWORD request = count > largestTransfer ? largestTransfer : static_cast<DWORD>(count);
    DWORD read = 0;
    if (!ReadFile(handleOf(handle), bytes, request, &read, nullptr)) {
        failWithLastError(error);
        return -1;
    }
    return read;
}

bool platformFileWrite(int64_t handle, const uint8_t* bytes, uint64_t count, int32_t* error)
{
    while (count > 0) {
        DWORD request = count > largestTransfer ? largestTransfer : static_cast<DWORD>(count);
        DWORD written = 0;
        if (!WriteFile(handleOf(handle), bytes, request, &written, nullptr) || written == 0) {
            failWithLastError(error);
            return false;
        }
        bytes += written;
        count -= written;
    }
    return true;
}

bool platformFileSeek(int64_t handle, int64_t offset, int32_t* error)
{
    LARGE_INTEGER distance;
    distance.QuadPart = offset;
    if (!SetFilePointerEx(handleOf(handle), distance, nullptr, FILE_BEGIN)) {
        failWithLastError(error);
        return false;
    }
    return true;
}

int64_t platformFileSize(int64_t handle, int32_t* error)
{
    LARGE_INTEGER size;
    if (!GetFileSizeEx(handleOf(handle), &size)) {
        failWithLastError(error);
        return -1;
    }
    return size.QuadPart;
}

void platformFileClose(int64_t handle)
{
    CloseHandle(handleOf(handle));
}

// A console delivers UTF-16 (ReadConsoleW), converted here; a pipe or file delivers bytes as they are.
int64_t platformReadInput(uint8_t* bytes, uint64_t count)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr || input == INVALID_HANDLE_VALUE || count == 0) {
        return 0;
    }
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode)) {
        wchar_t wide[1024];
        // Each UTF-16 unit becomes at most 3 UTF-8 bytes.
        DWORD want = static_cast<DWORD>(count / 3 < 1024 ? count / 3 : 1024);
        DWORD got = 0;
        if (want == 0 || !ReadConsoleW(input, wide, want, &got, nullptr) || got == 0) {
            return 0;
        }
        int n = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(got), reinterpret_cast<char*>(bytes), static_cast<int>(count), nullptr, nullptr);
        return n > 0 ? n : 0;
    }
    DWORD request = count > largestTransfer ? largestTransfer : static_cast<DWORD>(count);
    DWORD read = 0;
    if (!ReadFile(input, bytes, request, &read, nullptr)) {
        return 0;
    }
    return read;
}

int64_t platformMonotonicNanoseconds()
{
    static LARGE_INTEGER frequency = {};
    if (frequency.QuadPart == 0) {
        QueryPerformanceFrequency(&frequency);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    int64_t ticks = now.QuadPart;
    int64_t perSecond = frequency.QuadPart;
    return (ticks / perSecond) * 1000000000 + (ticks % perSecond) * 1000000000 / perSecond;
}

void* platformLoadLibrary(const uint8_t* path, uint64_t pathCount, int32_t* error)
{
    wchar_t stackPath[MAX_PATH + 1];
    int wideCount = pathCount > 32767 ? 0
                                      : MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(path),
                                                            static_cast<int>(pathCount), nullptr, 0);
    if (wideCount <= 0) {
        fail(error, IoError::notFound);
        return nullptr;
    }
    wchar_t* wide = wideCount < MAX_PATH ? stackPath : static_cast<wchar_t*>(platformAllocate((static_cast<uint64_t>(wideCount) + 1) * sizeof(wchar_t)));
    if (wide == nullptr) {
        fail(error, IoError::other);
        return nullptr;
    }
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(path), static_cast<int>(pathCount), wide, wideCount);
    wide[wideCount] = 0;
    // The program handles the failure; Windows would show a message box first.
    DWORD mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &mode);
    // Windows looks for a bare name in the current directory and in PATH too, where others may put files. The flags
    // hold for the DLLs it needs as well.
    HMODULE module = LoadLibraryExW(wide, nullptr, isBareName(wide) ? LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 : 0);
    const DWORD code = GetLastError();
    SetThreadErrorMode(mode, nullptr);
    if (module == nullptr) {
        // PROC: it, or a DLL it needs, is another version (semantics.md, "New versions of a bob DLL").
        fail(error, code == ERROR_MOD_NOT_FOUND || code == ERROR_PROC_NOT_FOUND || code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? IoError::notFound : IoError::other);
    }
    if (wide != stackPath) {
        platformFree(wide);
    }
    return module;
}

int64_t platformWallNanoseconds()
{
    FILETIME time;
    GetSystemTimePreciseAsFileTime(&time);
    // 100 ns units since 1601-01-01; 11644473600 s between that and 1970-01-01.
    int64_t units = (static_cast<int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    return (units - 116444736000000000LL) * 100;
}

}
