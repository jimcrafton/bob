#include "codegen/natvis.h"

#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Metadata.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <algorithm>

namespace bob::codegen::detail {

namespace {

// More fields than this in one line help nobody: expanding the value shows them all.
constexpr size_t summaryFields = 6;

bool isReadable(llvm::StringRef name)
{
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return llvm::isAlnum(c) || c == '_' || c == '.'; });
}

// Names bob allows and a C++ expression can't use.
bool isCppKeyword(llvm::StringRef name)
{
    static const llvm::StringSet<> keywords = {
        "alignas", "alignof", "asm", "auto", "bool", "break", "case", "catch", "char", "class", "const", "constexpr", "continue", "decltype",
        "default", "delete", "do", "double", "else", "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto", "if",
        "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "nullptr", "operator", "private", "protected", "public", "register",
        "return", "short", "signed", "sizeof", "static", "struct", "switch", "template", "this", "throw", "true", "try", "typedef", "typeid",
        "typename", "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while"};
    return keywords.contains(name);
}

}

void Natvis::add(const std::string& name, const std::string& body)
{
    if (isReadable(name)) {
        entries_.push_back("  <Type Name=\"" + name + "\">\n" + body + "  </Type>\n");
    }
}

void Natvis::record(const std::string& name, const std::vector<std::string>& fields)
{
    std::string text;
    size_t shown = 0;
    for (const std::string& field : fields) {
        if (shown == summaryFields) {
            text += ", ...";
            break;
        }
        text += (text.empty() ? "" : ", ") + field + " = " + (isCppKeyword(field) ? "?" : "{" + field + "}");
        ++shown;
    }
    add(name, "    <DisplayString>(" + text + ")</DisplayString>\n");
}

void Natvis::object(const std::string& name)
{
    add(name, "    <DisplayString>" + name + "</DisplayString>\n");
}

void Natvis::emit(llvm::Module& module) const
{
    if (entries_.empty()) {
        return;
    }
    // Each entry ends with a NUL.
    std::string text;
    for (const std::string& entry : entries_) {
        text += entry;
        text += '\0';
    }
    llvm::Constant* bytes = llvm::ConstantDataArray::getString(module.getContext(), text, false);
    auto* global = new llvm::GlobalVariable(module, bytes->getType(), true, llvm::GlobalValue::PrivateLinkage, bytes, "natvis");
    global->setSection(natvisSection);
    global->setAlignment(llvm::Align(1));
    global->setMetadata(llvm::LLVMContext::MD_exclude, llvm::MDNode::get(module.getContext(), {}));
    llvm::appendToCompilerUsed(module, {global});
}

}
