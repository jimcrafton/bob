#include "explainGenerics.h"

#include "ast/ast.h"
#include "semanticModel.h"
#include "source/sourceFile.h"

#include <llvm/Object/ObjectFile.h>
#include <llvm/Object/SymbolSize.h>

#include <algorithm>
#include <map>
#include <vector>

namespace bob::driver {

namespace {

std::string counted(size_t count, const std::string& what)
{
    return std::to_string(count) + " " + what + (count == 1 ? "" : "s");
}

// The messages an `extends` added; `added` has those of every block that extends the type.
std::vector<const sema::MessageInfo*> messagesOf(const sema::GenericCopy& copy)
{
    std::vector<const sema::MessageInfo*> messages;
    for (const sema::MessageInfo* message : copy.added != nullptr ? copy.added->messageList : std::vector<sema::MessageInfo*>{}) {   // null when its types don't fit
        if (message->origin.copy == &copy) {
            messages.push_back(message);
        }
    }
    return messages;
}

// What its functions are called: `bob.app.Stack of: int32.push:`, and for an extension's messages their own names. Each
// may be followed by a `.` and more, as a block's function is.
std::vector<std::string> symbolsOf(const sema::GenericCopy& copy)
{
    std::vector<std::string> names;
    if (copy.classInfo != nullptr) {
        names.push_back("bob." + copy.classInfo->unitName + "." + copy.classInfo->name);
    }
    for (const sema::MessageInfo* message : messagesOf(copy)) {
        names.push_back(message->symbolName);
    }
    return names;
}

// `'Stack of: int32'`, or `'array of: Job>>map:' (T: Job, R: string)`.
std::string nameOf(const sema::GenericCopy& copy)
{
    if (copy.classInfo != nullptr) {
        return "'" + copy.classInfo->name + "'";
    }
    std::string name;
    for (const sema::MessageInfo* message : messagesOf(copy)) {
        if (message->selector.rfind("core.", 0) == 0) {
            continue;   // no program can send it
        }
        name += (name.empty() ? "'" : ", '") + sema::typeName(copy.extended) + ">>" + message->selector + "'";
    }
    if (name.empty()) {
        return "what '" + sema::typeName(copy.extended) + ">>" + (copy.neededBy != nullptr ? copy.neededBy->selector : copy.selector) + "' runs";
    }
    if (copy.isFromArguments) {
        std::string blanks;
        for (size_t i = 0; i < copy.arguments.size(); ++i) {
            const sema::GenericArgument& argument = copy.arguments[i];
            blanks += (i == 0 ? "" : ", ") + ast::nodeCast<ast::GenericParam>(copy.block->params[i])->name + ": " + (argument.isValue ? argument.text : sema::typeName(argument.type));
        }
        name += " (" + blanks + ")";
    }
    return name;
}

}

bool explainGenerics(const sema::SemanticModel& model, const SourceFile& file, const std::string& objectPath, std::string& text)
{
    llvm::Expected<llvm::object::OwningBinary<llvm::object::ObjectFile>> object = llvm::object::ObjectFile::createObjectFile(objectPath);
    if (!object) {
        text = "cannot read '" + objectPath + "': " + llvm::toString(object.takeError());
        return false;
    }
    uint64_t inUnit = 0;
    for (const llvm::object::SectionRef& section : object->getBinary()->sections()) {
        inUnit += section.isText() ? section.getSize() : 0;
    }
    std::map<std::string, uint64_t> functions;
    for (const auto& [symbol, size] : llvm::object::computeSymbolSizes(*object->getBinary())) {
        llvm::Expected<llvm::object::SymbolRef::Type> type = symbol.getType();
        llvm::Expected<llvm::StringRef> name = symbol.getName();
        if (type && name && *type == llvm::object::SymbolRef::ST_Function && size > 0) {
            // Mach-O has an underscore before every symbol.
            functions.emplace((object->getBinary()->isMachO() ? name->drop_front() : *name).str(), size);
        }
        llvm::consumeError(type.takeError());
        llvm::consumeError(name.takeError());
    }

    struct Line {
        uint64_t bytes = 0;
        std::string text;
    };
    std::vector<Line> lines;
    uint64_t inAll = 0;
    for (const auto& copy : model.genericCopies) {
        const std::vector<std::string> names = symbolsOf(*copy);
        if (names.empty()) {
            continue;
        }
        uint64_t bytes = 0;
        size_t count = 0;
        for (const std::string& name : names) {
            for (auto each = functions.lower_bound(name); each != functions.end() && each->first.starts_with(name); ++each) {
                if (each->first.size() == name.size() || each->first[name.size()] == '.') {
                    bytes += each->second;
                    ++count;
                }
            }
        }
        // The use that isn't in another copy: what the unit itself says.
        const sema::GenericCopy* asked = copy.get();
        while (asked->neededBy != nullptr) {
            asked = asked->neededBy;
        }
        const LineColumn at = file.lineColumn(asked->use->range.begin);
        std::string line = file.path() + ":" + std::to_string(at.line) + ":" + std::to_string(at.column) + ": " + nameOf(*copy) + " -> ";
        line += count == 0 ? "no code of its own (inlined where it's used, or never sent)" : counted(bytes, "byte") + " in " + counted(count, "function");
        if (copy->classInfo != nullptr && copy->classInfo->isShared && count > 0) {
            line += "; the linker keeps one for all units";
        }
        if (copy->neededBy != nullptr && !model.isFromCore(sema::Origin{nullptr, false, "", copy.get()})) {
            line += "; needed by " + (copy->neededBy->pattern != nullptr ? "'" + copy->neededBy->name() + "'" : symbolsOf(*copy->neededBy).empty() ? std::string("another") : nameOf(*copy->neededBy));
        }
        inAll += bytes;
        lines.push_back({bytes, line});
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.bytes > b.bytes; });
    for (const Line& line : lines) {
        text += line.text + "\n";
    }
    text += file.path() + ": " + counted(lines.size(), "filled-in generic") + ", " + std::to_string(inAll) + " of this unit's " + counted(inUnit, "byte") + " of code\n";
    return true;
}

}
