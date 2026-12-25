#include "codegen/debugInfo.h"

#include "source/pathText.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/MD5.h>

#include <filesystem>

namespace bob::codegen::detail {

DebugInfo::DebugInfo(llvm::Module& module, const SourceFile& source, bool optimized)
    : module_(module), source_(source), builder_(module), optimized_(optimized)
{
    module.addModuleFlag(llvm::Module::Warning, "CodeView", 1);
    module.addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);

    // Absolute, so a debugger finds the file wherever it runs; the hash tells it when the file has changed.
    std::error_code error;
    std::filesystem::path path = std::filesystem::absolute(pathFromUtf8(source.path()), error);
    if (error) {
        path = pathFromUtf8(source.path());
    }
    path = path.lexically_normal();
    llvm::MD5 hash;
    hash.update(llvm::StringRef(source.text().data(), source.text().size()));
    llvm::MD5::MD5Result digest;
    hash.final(digest);
    llvm::SmallString<32> digestText = digest.digest();
    file_ = builder_.createFile(utf8FromPath(path.filename()), utf8FromPath(path.parent_path()),
                                llvm::DIFile::ChecksumInfo<llvm::StringRef>(llvm::DIFile::CSK_MD5, digestText));

    // CodeView has no code for bob, and LLVM writes a language it doesn't know as MASM. As C++,
    // debuggers use their C++ expression evaluator, which Natvis needs too.
    builder_.createCompileUnit(llvm::DISourceLanguageName(llvm::dwarf::DW_LANG_C_plus_plus), file_, "bobc", optimized, "", 0);
}

void DebugInfo::describe(llvm::Function* function, const std::string& name, uint32_t offset, bool artificial)
{
    uint32_t line = source_.lineColumn(offset).line;
    llvm::DISubprogram::DISPFlags flags = llvm::DISubprogram::SPFlagDefinition;
    if (function->hasLocalLinkage()) {
        flags |= llvm::DISubprogram::SPFlagLocalToUnit;
    }
    if (optimized_) {
        flags |= llvm::DISubprogram::SPFlagOptimized;
    }
    llvm::DISubroutineType* type = builder_.createSubroutineType(builder_.getOrCreateTypeArray({}));
    llvm::DINode::DIFlags nodeFlags = llvm::DINode::FlagPrototyped;
    if (artificial) {
        nodeFlags |= llvm::DINode::FlagArtificial;
    }
    // Scoped to the file, blocks too: LLVM puts an enclosing function's name in front of a CodeView
    // name ("A>>b:::[]"), so a block's name says which message it's in instead.
    function->setSubprogram(builder_.createFunction(file_, name, function->getName(), file_, line, type, line, nodeFlags, flags));
}

llvm::DebugLoc DebugInfo::at(const llvm::Function* function, uint32_t offset) const
{
    llvm::DISubprogram* scope = function != nullptr ? function->getSubprogram() : nullptr;
    if (scope == nullptr) {
        return {};
    }
    LineColumn place = source_.lineColumn(offset);
    return llvm::DILocation::get(module_.getContext(), place.line, place.column, scope);
}

void DebugInfo::finish()
{
    for (llvm::Function& function : module_) {
        if (function.isDeclaration()) {
            continue;
        }
        // Every function can be unwound through, whatever the optimizer learns about it.
        function.setUWTableKind(llvm::UWTableKind::Async);
        llvm::DISubprogram* scope = function.getSubprogram();
        for (llvm::BasicBlock& block : function) {
            for (llvm::Instruction& instruction : block) {
                if (scope == nullptr) {
                    instruction.setDebugLoc(llvm::DebugLoc());
                }
                else if (!instruction.getDebugLoc() && !llvm::isa<llvm::AllocaInst>(instruction)) {
                    instruction.setDebugLoc(llvm::DILocation::get(module_.getContext(), scope->getLine(), 0, scope));
                }
            }
        }
    }
    builder_.finalize();
}

}
