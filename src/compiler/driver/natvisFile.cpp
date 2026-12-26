#include "driver/natvisFile.h"

#include "codegen/natvis.h"

#include <llvm/ADT/StringRef.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/Object/Archive.h>
#include <llvm/Object/COFF.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

namespace bob::driver {

namespace {

class Collector {
public:
    void readFile(const std::string& path)
    {
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path, false, false);
        if (!buffer) {
            return;
        }
        llvm::MemoryBufferRef file = (*buffer)->getMemBufferRef();
        if (!file.getBuffer().starts_with(llvm::object::ArchiveMagic)) {
            readObject(file);
            return;
        }
        llvm::Expected<std::unique_ptr<llvm::object::Archive>> archive = llvm::object::Archive::create(file);
        if (!archive) {
            llvm::consumeError(archive.takeError());
            return;
        }
        llvm::Error error = llvm::Error::success();
        for (const llvm::object::Archive::Child& child : (*archive)->children(error)) {
            llvm::Expected<llvm::MemoryBufferRef> member = child.getMemoryBufferRef();
            if (!member) {
                llvm::consumeError(member.takeError());
                continue;
            }
            readObject(*member);
        }
        llvm::consumeError(std::move(error));
    }

    // In link order, each once: modules describe the types they import too.
    const std::vector<std::string>& entries() const { return entries_; }

private:
    void readObject(llvm::MemoryBufferRef file)
    {
        // An import library's members aren't objects.
        llvm::Expected<std::unique_ptr<llvm::object::COFFObjectFile>> object = llvm::object::COFFObjectFile::create(file);
        if (!object) {
            llvm::consumeError(object.takeError());
            return;
        }
        for (const llvm::object::SectionRef& section : (*object)->sections()) {
            llvm::Expected<llvm::StringRef> name = section.getName();
            if (!name) {
                llvm::consumeError(name.takeError());
                continue;
            }
            if (*name != codegen::natvisSection) {
                continue;
            }
            llvm::Expected<llvm::StringRef> contents = section.getContents();
            if (!contents) {
                llvm::consumeError(contents.takeError());
                continue;
            }
            llvm::StringRef rest = *contents;
            while (!rest.empty()) {
                auto [entry, after] = rest.split('\0');
                rest = after;
                if (!entry.empty() && seen_.insert(entry).second) {
                    entries_.push_back(entry.str());
                }
            }
        }
    }

    std::vector<std::string> entries_;
    llvm::StringSet<> seen_;
};

}

std::optional<std::string> writeNatvis(const std::vector<std::string>& inputs, const std::string& path)
{
    Collector collector;
    for (const std::string& input : inputs) {
        collector.readFile(input);
    }
    std::error_code error;
    llvm::raw_fd_ostream file(path, error);
    if (error) {
        return "cannot write '" + path + "': " + error.message();
    }
    file << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<AutoVisualizer xmlns=\"http://schemas.microsoft.com/vstudio/debugger/natvis/2010\">\n";
    for (const std::string& entry : collector.entries()) {
        file << entry;
    }
    file << "</AutoVisualizer>\n";
    return std::nullopt;
}

}
