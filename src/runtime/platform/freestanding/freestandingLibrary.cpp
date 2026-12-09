#include "abi.h"
#include "bobRuntime.h"
#include "platform.h"
#include "runtimeInternal.h"

// `Library loadImage:` (design §6.9, docs/semantics.md "bob DLLs"): the freestanding
// program maps a bob DLL's file itself and resolves its imports from the runtime it
// carries, so a kernel and the DLLs it loads share one heap and one class registry.

namespace {

using bob::abi::IoError;
using bob::runtime::copyBytes;

struct RuntimeExport {
    const char* name;
    void* address;
};

const RuntimeExport runtimeExports[] = {
#define BOB_RUNTIME_FUNCTION(name) {#name, reinterpret_cast<void*>(&name)},
#define BOB_RUNTIME_DATA(name) {#name, &name},
#include "runtimeExports.inc"
#undef BOB_RUNTIME_FUNCTION
#undef BOB_RUNTIME_DATA
};

struct LoadedImage {
    uint8_t* base;
    uint32_t imageSize;
    uint32_t exportRva;
    uint32_t exportSize;
};

constexpr uint32_t maxLoadedImages = 64;
LoadedImage loadedImages[maxLoadedImages];
uint32_t loadedImageCount = 0;

constexpr uint16_t machineAmd64 = 0x8664;
constexpr uint16_t pe32Plus = 0x20B;
constexpr uint32_t exportDirectory = 0;
constexpr uint32_t importDirectory = 1;
constexpr uint32_t relocationDirectory = 5;
constexpr uint32_t tlsDirectory = 9;
constexpr uint16_t relocationAbsolute = 0;
constexpr uint16_t relocationDir64 = 10;
constexpr uint64_t importByOrdinal = 1ull << 63;

template <typename T>
T read(const uint8_t* at)
{
    T value;
    copyBytes(&value, at, sizeof(T));
    return value;
}

template <typename T>
void write(uint8_t* at, T value)
{
    copyBytes(at, &value, sizeof(T));
}

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool sameName(const char* a, const char* b, bool ignoreCase)
{
    for (; *a != 0 && *b != 0; ++a, ++b) {
        if (ignoreCase ? lower(*a) != lower(*b) : *a != *b) {
            return false;
        }
    }
    return *a == *b;
}

// Everything the loader reads lies inside the mapped image: `rva` .. `rva + count`.
bool inImage(uint32_t imageSize, uint64_t rva, uint64_t count)
{
    return rva <= imageSize && count <= imageSize - rva;
}

// A NUL-terminated name inside the image.
const char* nameAt(uint8_t* base, uint32_t imageSize, uint32_t rva)
{
    if (rva >= imageSize) {
        return nullptr;
    }
    for (uint32_t i = rva; i < imageSize; ++i) {
        if (base[i] == 0) {
            return reinterpret_cast<const char*>(base + rva);
        }
    }
    return nullptr;
}

void* runtimeSymbol(const char* name)
{
    for (const RuntimeExport& entry : runtimeExports) {
        if (sameName(entry.name, name, false)) {
            return entry.address;
        }
    }
    return nullptr;
}

// A bob DLL loaded earlier, by the name its export directory gives.
const LoadedImage* loadedNamed(const char* name)
{
    for (uint32_t i = 0; i < loadedImageCount; ++i) {
        const LoadedImage& image = loadedImages[i];
        if (image.exportSize < 40) {
            continue;
        }
        const char* own = nameAt(image.base, image.imageSize, read<uint32_t>(image.base + image.exportRva + 12));
        if (own != nullptr && sameName(own, name, true)) {
            return &image;
        }
    }
    return nullptr;
}

void* exportedSymbol(const LoadedImage& image, const char* name)
{
    const uint8_t* directory = image.base + image.exportRva;
    uint32_t nameCount = read<uint32_t>(directory + 24);
    uint32_t functions = read<uint32_t>(directory + 28);
    uint32_t names = read<uint32_t>(directory + 32);
    uint32_t ordinals = read<uint32_t>(directory + 36);
    if (!inImage(image.imageSize, names, nameCount * 4ull) || !inImage(image.imageSize, ordinals, nameCount * 2ull)) {
        return nullptr;
    }
    for (uint32_t i = 0; i < nameCount; ++i) {
        const char* exported = nameAt(image.base, image.imageSize, read<uint32_t>(image.base + names + i * 4));
        if (exported == nullptr || !sameName(exported, name, false)) {
            continue;
        }
        uint16_t index = read<uint16_t>(image.base + ordinals + i * 2);
        uint32_t rva = inImage(image.imageSize, functions + index * 4ull, 4) ? read<uint32_t>(image.base + functions + index * 4) : 0;
        // A forwarder's RVA points back into the export directory: not supported.
        if (rva == 0 || rva >= image.imageSize || (rva >= image.exportRva && rva < image.exportRva + image.exportSize)) {
            return nullptr;
        }
        return image.base + rva;
    }
    return nullptr;
}

struct DataDirectory {
    uint32_t rva;
    uint32_t size;
};

IoError applyRelocations(uint8_t* base, uint32_t imageSize, DataDirectory relocations, uint64_t delta)
{
    if (!inImage(imageSize, relocations.rva, relocations.size)) {
        return IoError::other;
    }
    uint32_t offset = 0;
    while (offset + 8 <= relocations.size) {
        uint8_t* block = base + relocations.rva + offset;
        uint32_t page = read<uint32_t>(block);
        uint32_t blockSize = read<uint32_t>(block + 4);
        if (blockSize < 8 || blockSize > relocations.size - offset) {
            return IoError::other;
        }
        for (uint32_t e = 0; e < (blockSize - 8) / 2; ++e) {
            uint16_t item = read<uint16_t>(block + 8 + e * 2);
            uint16_t kind = static_cast<uint16_t>(item >> 12);
            if (kind == relocationAbsolute) {
                continue;
            }
            uint64_t target = static_cast<uint64_t>(page) + (item & 0xFFF);
            if (kind != relocationDir64 || !inImage(imageSize, target, 8)) {
                return IoError::other;
            }
            write<uint64_t>(base + target, read<uint64_t>(base + target) + delta);
        }
        offset += blockSize;
    }
    return IoError::none;
}

IoError resolveImports(uint8_t* base, uint32_t imageSize, DataDirectory imports)
{
    if (imports.rva == 0) {
        return IoError::none;
    }
    if (!inImage(imageSize, imports.rva, imports.size)) {
        return IoError::other;
    }
    for (uint32_t at = imports.rva; inImage(imageSize, at, 20); at += 20) {
        uint32_t lookupRva = read<uint32_t>(base + at);
        uint32_t nameRva = read<uint32_t>(base + at + 12);
        uint32_t addressRva = read<uint32_t>(base + at + 16);
        if (nameRva == 0) {
            return IoError::none;
        }
        const char* dllName = nameAt(base, imageSize, nameRva);
        if (dllName == nullptr) {
            return IoError::other;
        }
        bool fromRuntime = sameName(dllName, bob::abi::sharedRuntimeDllName, true);
        const LoadedImage* from = fromRuntime ? nullptr : loadedNamed(dllName);
        if (!fromRuntime && from == nullptr) {
            return IoError::notFound;
        }
        if (lookupRva == 0) {
            lookupRva = addressRva;
        }
        for (uint32_t i = 0;; ++i) {
            if (!inImage(imageSize, lookupRva + i * 8ull, 8) || !inImage(imageSize, addressRva + i * 8ull, 8)) {
                return IoError::other;
            }
            uint64_t thunk = read<uint64_t>(base + lookupRva + i * 8);
            if (thunk == 0) {
                break;
            }
            if ((thunk & importByOrdinal) != 0 || thunk > 0xFFFFFFFF) {
                return IoError::other;
            }
            const char* symbol = nameAt(base, imageSize, static_cast<uint32_t>(thunk) + 2);
            if (symbol == nullptr) {
                return IoError::other;
            }
            void* address = fromRuntime ? runtimeSymbol(symbol) : exportedSymbol(*from, symbol);
            if (address == nullptr) {
                return IoError::notFound;
            }
            write<uint64_t>(base + addressRva + i * 8, reinterpret_cast<uint64_t>(address));
        }
    }
    return IoError::other;
}

void* fail(int32_t* error, IoError code)
{
    *error = static_cast<int32_t>(code);
    return nullptr;
}

}

void* bobLibraryLoadImage(const uint8_t* file, uint64_t count, int32_t* error)
{
    if (file == nullptr || count < 0x40 || read<uint16_t>(file) != 0x5A4D) {
        return fail(error, IoError::other);
    }
    uint32_t pe = read<uint32_t>(file + 0x3C);
    if (pe > count || count - pe < 24 + 112 || read<uint32_t>(file + pe) != 0x4550) {
        return fail(error, IoError::other);
    }
    const uint8_t* header = file + pe + 4;
    uint16_t sections = read<uint16_t>(header + 2);
    uint16_t optionalSize = read<uint16_t>(header + 16);
    const uint8_t* optional = header + 20;
    if (read<uint16_t>(header) != machineAmd64 || read<uint16_t>(optional) != pe32Plus || optionalSize < 112 ||
        pe + 24ull + optionalSize + sections * 40ull > count) {
        return fail(error, IoError::other);
    }
    uint32_t entryRva = read<uint32_t>(optional + 16);
    uint64_t preferred = read<uint64_t>(optional + 24);
    uint32_t imageSize = read<uint32_t>(optional + 56);
    uint32_t headerSize = read<uint32_t>(optional + 60);
    uint32_t directoryCount = read<uint32_t>(optional + 108);
    auto directory = [&](uint32_t index) {
        if (index >= directoryCount || 112 + (index + 1) * 8u > optionalSize) {
            return DataDirectory{0, 0};
        }
        return DataDirectory{read<uint32_t>(optional + 112 + index * 8), read<uint32_t>(optional + 116 + index * 8)};
    };
    // Thread-local data would need a TLS slot per thread; bob DLLs have none.
    if (directory(tlsDirectory).size != 0 || headerSize > imageSize || headerSize > count || loadedImageCount == maxLoadedImages) {
        return fail(error, IoError::other);
    }

    uint64_t pages = (static_cast<uint64_t>(imageSize) + bob::abi::platformPageSize - 1) / bob::abi::platformPageSize;
    auto* base = static_cast<uint8_t*>(bob::runtime::platformAllocatePages(pages));
    if (base == nullptr) {
        return fail(error, IoError::other);
    }
    auto release = [&](IoError code) {
        bob::runtime::platformFreePages(base, pages);
        return fail(error, code);
    };
    copyBytes(base, file, headerSize);
    const uint8_t* table = optional + optionalSize;
    for (uint16_t i = 0; i < sections; ++i) {
        const uint8_t* section = table + i * 40;
        uint32_t virtualAddress = read<uint32_t>(section + 12);
        uint32_t rawSize = read<uint32_t>(section + 16);
        uint32_t rawOffset = read<uint32_t>(section + 20);
        uint32_t virtualSize = read<uint32_t>(section + 8);
        uint32_t copied = virtualSize != 0 && virtualSize < rawSize ? virtualSize : rawSize;
        if (static_cast<uint64_t>(rawOffset) + copied > count || !inImage(imageSize, virtualAddress, copied)) {
            return release(IoError::other);
        }
        copyBytes(base + virtualAddress, file + rawOffset, copied);
    }

    IoError result = applyRelocations(base, imageSize, directory(relocationDirectory), reinterpret_cast<uint64_t>(base) - preferred);
    if (result == IoError::none) {
        result = resolveImports(base, imageSize, directory(importDirectory));
    }
    if (result != IoError::none) {
        return release(result);
    }
    DataDirectory exports = directory(exportDirectory);
    if (!inImage(imageSize, exports.rva, exports.size)) {
        return release(IoError::other);
    }
    loadedImages[loadedImageCount++] = {base, imageSize, exports.rva, exports.size};

    // The DLL's entry (abi::sharedDllEntrySymbol) registers its classes, as Windows would call it.
    if (entryRva != 0) {
        if (entryRva >= imageSize) {
            return fail(error, IoError::other);
        }
        auto entry = reinterpret_cast<int32_t (*)(void*, uint32_t, void*)>(base + entryRva);
        if (entry(base, 1, nullptr) == 0) {
            return fail(error, IoError::other);
        }
    }
    return base;
}
