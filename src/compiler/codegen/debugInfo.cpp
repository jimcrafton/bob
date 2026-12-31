#include "codegen/debugInfo.h"

#include "source/pathText.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/DebugInfo/CodeView/CodeView.h>
#include <llvm/DebugInfo/CodeView/Line.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Object/COFF.h>
#include <llvm/Support/Endian.h>
#include <llvm/Support/MD5.h>

#include <algorithm>
#include <filesystem>
#include <vector>

namespace bob::codegen::detail {

namespace {

// Absolute, so a debugger finds the file wherever it runs.
std::filesystem::path absolutePath(const SourceFile& source)
{
    std::error_code error;
    std::filesystem::path path = std::filesystem::absolute(pathFromUtf8(source.path()), error);
    if (error) {
        path = pathFromUtf8(source.path());
    }
    return path.lexically_normal();
}

}

DebugInfo::DebugInfo(llvm::Module& module, const sema::SemanticModel& model, const SourceFile& source, bool optimized, TargetSystem target)
    : module_(module), model_(model), source_(source), builder_(module), optimized_(optimized), target_(target)
{
    if (isDwarf()) {
        module.addModuleFlag(llvm::Module::Max, "Dwarf Version", 5);
    }
    else {
        module.addModuleFlag(llvm::Module::Warning, "CodeView", 1);
    }
    module.addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);

    // The hash tells a debugger when the file has changed.
    const std::filesystem::path path = absolutePath(source);
    llvm::MD5 hash;
    hash.update(llvm::StringRef(source.text().data(), source.text().size()));
    llvm::MD5::MD5Result digest;
    hash.final(digest);
    llvm::SmallString<32> digestText = digest.digest();
    file_ = builder_.createFile(utf8FromPath(path.filename()), folderOf(path),
                                llvm::DIFile::ChecksumInfo<llvm::StringRef>(llvm::DIFile::CSK_MD5, digestText));

    // CodeView has no code for bob, and LLVM writes a language it doesn't know as MASM. As C++,
    // debuggers use their C++ expression evaluator, which Natvis needs too. DWARF's debuggers don't know bob either.
    // gdb warns of LLVM's table of DWARF names, and debuggers make their own. gdb takes LLVM's word
    // for where a function's body starts only from a producer that starts with "clang ", so rustc's does too.
    const auto names = isDwarf() ? llvm::DICompileUnit::DebugNameTableKind::None : llvm::DICompileUnit::DebugNameTableKind::Default;
    builder_.createCompileUnit(llvm::DISourceLanguageName(llvm::dwarf::DW_LANG_C_plus_plus), file_, isDwarf() ? "clang LLVM (bobc)" : "bobc", optimized, "", 0, "",
                               llvm::DICompileUnit::DebugEmissionKind::FullDebug, 0, true, false, names);
}

// DWARF's debuggers separate folders at `/` only.
std::string DebugInfo::folderOf(const std::filesystem::path& path) const
{
    std::string folder = utf8FromPath(path.parent_path());
    if (isDwarf()) {
        std::replace(folder.begin(), folder.end(), '\\', '/');
    }
    return folder;
}

// Without a hash: all this unit read of the file is what its interface carries.
llvm::DIFile* DebugInfo::file(SourceRange at)
{
    const SourceFile* source = sema::placeOf(model_, &source_, at).file;
    if (source == &source_) {
        return file_;
    }
    llvm::DIFile*& file = otherFiles_[source];
    if (file == nullptr) {
        const std::filesystem::path path = absolutePath(*source);
        file = builder_.createFile(utf8FromPath(path.filename()), folderOf(path));
    }
    return file;
}

void DebugInfo::describe(llvm::Function* function, const std::string& name, SourceRange at, bool artificial,
                         llvm::DISubroutineType* signature, std::optional<SourceRange> body)
{
    uint32_t line = this->line(at);
    llvm::DISubprogram::DISPFlags flags = llvm::DISubprogram::SPFlagDefinition;
    if (function->hasLocalLinkage()) {
        flags |= llvm::DISubprogram::SPFlagLocalToUnit;
    }
    if (optimized_) {
        flags |= llvm::DISubprogram::SPFlagOptimized;
    }
    if (signature == nullptr) {
        signature = builder_.createSubroutineType(builder_.getOrCreateTypeArray({}));
    }
    llvm::DINode::DIFlags nodeFlags = llvm::DINode::FlagPrototyped;
    if (artificial) {
        nodeFlags |= llvm::DINode::FlagArtificial;
    }
    // Scoped to the file, blocks too: LLVM puts an enclosing function's name in front of a CodeView
    // name ("A>>b:::[]"), so a block's name says which message it's in instead.
    // DWARF doesn't have the symbol, which debuggers would show rather than bob's name. On macOS it has the name twice: lldb
    // shows that as it is, without types. On Linux lldb finds no function by a name it has twice.
    const llvm::StringRef symbol = !isDwarf() ? function->getName() : target_ == TargetSystem::macos ? llvm::StringRef(name) : llvm::StringRef();
    // LLVM puts the scope line on the frame setup, where no variable can be read yet.
    function->setSubprogram(builder_.createFunction(file(at), name, symbol, file(at), line, signature,
                                                    isDwarf() ? this->line(body.value_or(at)) : codeViewPrologueLine, nodeFlags, flags));
}

llvm::DebugLoc DebugInfo::at(const llvm::Function* function, SourceRange at, llvm::DIScope* scope) const
{
    if (function == nullptr || function->getSubprogram() == nullptr) {
        return {};
    }
    if (scope == nullptr) {
        scope = function->getSubprogram();
    }
    LineColumn place = sema::placeOf(model_, &source_, at).at;
    return llvm::DILocation::get(module_.getContext(), place.line, place.column, scope);
}

llvm::DILocalVariable* DebugInfo::variable(llvm::DIScope* scope, const std::string& name, uint32_t line, llvm::DIType* type, unsigned argument,
                                           bool artificial)
{
    // lldb leaves out what is artificial, and `self` is worth showing.
    llvm::DINode::DIFlags flags = artificial && !isDwarf() ? llvm::DINode::FlagArtificial : llvm::DINode::FlagZero;
    // Preserved when optimizing: the debugger lists it as optimized out rather than not at all.
    if (argument != 0) {
        return builder_.createParameterVariable(scope, name, argument, scope->getFile(), line, type, optimized_, flags);
    }
    return builder_.createAutoVariable(scope, name, scope->getFile(), line, type, optimized_, flags);
}

void DebugInfo::noteBlock(const llvm::BasicBlock* block)
{
    blockOrder_.try_emplace(block, blockOrder_.size());
}

void DebugInfo::orderBlocks(llvm::Function& function)
{
    std::vector<llvm::BasicBlock*> blocks;
    for (llvm::BasicBlock& block : function) {
        blocks.push_back(&block);
    }
    auto position = [&](const llvm::BasicBlock* block) {
        auto found = blockOrder_.find(block);
        return found != blockOrder_.end() ? found->second : SIZE_MAX;
    };
    std::stable_sort(blocks.begin() + 1, blocks.end(),
                     [&](const llvm::BasicBlock* a, const llvm::BasicBlock* b) { return position(a) < position(b); });
    for (size_t i = 1; i < blocks.size(); ++i) {
        blocks[i]->moveAfter(blocks[i - 1]);
    }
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
        if (scope != nullptr && !optimized_) {
            orderBlocks(function);
        }
        for (llvm::BasicBlock& block : function) {
            for (llvm::Instruction& instruction : block) {
                if (scope == nullptr) {
                    instruction.setDebugLoc(llvm::DebugLoc());
                }
                else if (!instruction.getDebugLoc() && !llvm::isa<llvm::AllocaInst>(instruction)) {
                    instruction.setDebugLoc(llvm::DILocation::get(module_.getContext(), hiddenLine(), 0, scope));
                }
            }
        }
    }
    builder_.finalize();
}

llvm::Error hidePrologues(llvm::MutableArrayRef<char> object)
{
    using namespace llvm::support::endian;
    llvm::MemoryBufferRef buffer(llvm::StringRef(object.data(), object.size()), "object");
    llvm::Expected<std::unique_ptr<llvm::object::COFFObjectFile>> file = llvm::object::COFFObjectFile::create(buffer);
    if (!file) {
        return file.takeError();
    }
    for (const llvm::object::SectionRef& section : (*file)->sections()) {
        llvm::Expected<llvm::StringRef> name = section.getName();
        if (!name) {
            return name.takeError();
        }
        if (*name != ".debug$S") {
            continue;
        }
        llvm::Expected<llvm::StringRef> contents = section.getContents();
        if (!contents) {
            return contents.takeError();
        }
        // After a signature: subsections, each with its kind and size. One of lines has a header of 12 bytes,
        // then for each file its own of 12 (which file, how many lines, the size of it all), the lines
        // (offset, line and flags) and their columns.
        char* const data = object.data() + (contents->data() - object.data());
        const uint64_t size = contents->size();
        for (uint64_t at = 4; at + 8 <= size;) {
            const uint32_t kind = read32le(data + at);
            const uint64_t end = std::min(size, at + 8 + read32le(data + at + 4));
            if (kind == static_cast<uint32_t>(llvm::codeview::DebugSubsectionKind::Lines)) {
                for (uint64_t block = at + 8 + 12; block + 12 <= end;) {
                    const uint32_t count = read32le(data + block + 4);
                    const uint32_t blockSize = read32le(data + block + 8);
                    for (uint64_t i = 0; i < count && block + 12 + (i + 1) * 8 <= end; ++i) {
                        char* const entry = data + block + 12 + i * 8 + 4;
                        const uint32_t line = read32le(entry);
                        if ((line & llvm::codeview::LineInfo::StartLineMask) == DebugInfo::codeViewPrologueLine) {
                            write32le(entry, (line & ~llvm::codeview::LineInfo::StartLineMask) | DebugInfo::codeViewHiddenLine);
                        }
                    }
                    block += std::max(blockSize, 12u);
                }
            }
            at = llvm::alignTo(end, 4);
        }
    }
    return llvm::Error::success();
}

}
