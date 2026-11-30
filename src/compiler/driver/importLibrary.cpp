#include "driver/importLibrary.h"

#include <llvm/Object/COFFImportFile.h>
#include <llvm/Object/COFFModuleDefinition.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>

namespace bob::driver {

std::optional<std::string> writeImportLibrary(const std::string& defPath, const std::string& libPath)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(defPath);
    if (!buffer) {
        return "cannot read '" + defPath + "': " + buffer.getError().message();
    }
    llvm::Expected<llvm::object::COFFModuleDefinition> definition =
        llvm::object::parseCOFFModuleDefinition(**buffer, llvm::COFF::IMAGE_FILE_MACHINE_AMD64, false, false);
    if (!definition) {
        return "'" + defPath + "' isn't a valid module-definition file: " + llvm::toString(definition.takeError());
    }
    // `LIBRARY user32.dll`; without that line, the .def file's own name.
    std::string dll = definition->OutputFile;
    if (dll.empty()) {
        dll = std::string(llvm::sys::path::stem(defPath)) + ".dll";
    }
    if (llvm::Error error = llvm::object::writeImportLibrary(dll, libPath, definition->Exports, llvm::COFF::IMAGE_FILE_MACHINE_AMD64, false)) {
        return "cannot write the import library '" + libPath + "': " + llvm::toString(std::move(error));
    }
    return std::nullopt;
}

}
