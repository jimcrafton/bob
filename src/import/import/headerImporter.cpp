#include "import/headerImporter.h"

#include "lexer/lexer.h"

#include <clang-c/Index.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>

namespace bob::import {

namespace {

std::string take(CXString value)
{
    const char* text = clang_getCString(value);
    std::string result = text != nullptr ? text : "";
    clang_disposeString(value);
    return result;
}

std::string spelling(CXCursor cursor)
{
    return take(clang_getCursorSpelling(cursor));
}

std::string typeSpelling(CXType type)
{
    return take(clang_getTypeSpelling(type));
}

std::string usr(CXCursor cursor)
{
    return take(clang_getCursorUSR(cursor));
}

bool anyMatch(const std::vector<std::string>& patterns, const std::string& name)
{
    for (const std::string& pattern : patterns) {
        if (matchesPattern(pattern, name)) {
            return true;
        }
    }
    return false;
}

// As interfaces write it: a type with a space in it is grouped when nested.
std::string grouped(const std::string& type)
{
    bool compound = type.find(' ') != std::string::npos || type.back() == '?';
    return compound && type.front() != '{' ? "[" + type + "]" : type;
}

bool startsUpper(const std::string& name)
{
    return !name.empty() && std::isupper(static_cast<unsigned char>(name[0])) != 0;
}

std::string capitalized(std::string name)
{
    if (!name.empty()) {
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    return name;
}

// A field or parameter name bob accepts: starts lower case, isn't reserved.
std::string bobName(std::string name, size_t index)
{
    while (!name.empty() && name.front() == '_') {
        name.erase(name.begin());
    }
    if (name.empty()) {
        return "arg" + std::to_string(index);
    }
    name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
    if (lexer::isReservedWord(name)) {
        name += "Value";
    }
    return name;
}

// Hungarian prefixes dropped from parameter labels (lpClassName -> className).
std::string withoutPrefix(const std::string& name)
{
    static const char* const prefixes[] = {"lpsz", "lpfn", "lpcw", "lpc", "lp", "psz", "pfn", "cch", "dw", "cb", "sz", "h", "n", "u", "b", "w", "l", "p", "f", "i"};
    if (name == "wParam" || name == "lParam") {
        return name;
    }
    for (const char* prefix : prefixes) {
        std::string p = prefix;
        if (name.size() > p.size() + 1 && name.compare(0, p.size(), p) == 0 && std::isupper(static_cast<unsigned char>(name[p.size()])) != 0) {
            return name.substr(p.size());
        }
    }
    return name;
}

const char* builtinName(CXTypeKind kind)
{
    switch (kind) {
    case CXType_Bool:
        return "bool";
    case CXType_Char_U:
    case CXType_UChar:
        return "uint8";
    case CXType_Char_S:
    case CXType_SChar:
        return "int8";
    case CXType_WChar:
    case CXType_Char16:
    case CXType_UShort:
        return "uint16";
    case CXType_Short:
        return "int16";
    case CXType_Char32:
    case CXType_UInt:
    case CXType_ULong:  // 32 bits on Windows
        return "uint32";
    case CXType_Int:
    case CXType_Long:
        return "int32";
    case CXType_ULongLong:
        return "uint64";
    case CXType_LongLong:
        return "int64";
    case CXType_Float:
        return "real32";
    case CXType_Double:
    case CXType_LongDouble:  // the same as double on Windows
        return "real64";
    default:
        return nullptr;
    }
}

// The function type a pointer points at, keeping its parameters' typedef names
// (HWND, not struct HWND__*) where libclang exposes them.
CXType sugaredFunction(CXType pointee)
{
    for (int i = 0; i < 16; ++i) {
        if (pointee.kind == CXType_FunctionProto || pointee.kind == CXType_FunctionNoProto) {
            return pointee;
        }
        if (pointee.kind == CXType_Attributed) {
            pointee = clang_Type_getModifiedType(pointee);
        }
        else if (pointee.kind == CXType_Elaborated) {
            pointee = clang_Type_getNamedType(pointee);
        }
        else {
            break;
        }
    }
    return clang_getCanonicalType(pointee);
}

uint64_t alignUp(uint64_t value, uint64_t alignment)
{
    return alignment <= 1 ? value : (value + alignment - 1) / alignment * alignment;
}

class Importer {
public:
    Importer(const ImportManifest& manifest, const std::string& manifestName, ImportResult& result)
        : manifest_(manifest), manifestName_(manifestName), result_(result)
    {
    }

    void run();

private:
    bool parse(const std::string& tail);
    void collectNames();
    void evaluateConstants();
    void bindFunctions();
    void bindTypes();
    void write();

    bool mapType(CXType type, std::string& out, std::string& why);
    bool mapTypedef(CXType type, std::string& out, std::string& why);
    bool mapRecord(CXCursor decl, const std::string& preferred, std::string& out, std::string& why);
    bool mapFunctionType(CXType function, std::string& out, std::string& why);
    bool isHandle(const std::string& name, CXType canonical) const;
    int cStringKind(CXType type) const;
    void declare(const std::string& name, const std::string& text, bool isRecord = false);

    const ImportManifest& manifest_;
    const std::string& manifestName_;
    ImportResult& result_;
    CXIndex index_ = nullptr;
    CXTranslationUnit unit_ = nullptr;
    std::string source_;
    int headerLines_ = 0;

    std::vector<std::string> macroNames_;
    std::vector<std::pair<std::string, CXCursor>> enumConstants_;
    std::vector<std::pair<std::string, std::string>> constants_;  // name, ` := value` (or `: bool := …`)

    // Type declarations in dependency order, and what each bob name stands for.
    std::vector<std::string> declarations_;
    std::set<std::string> declared_;
    std::map<std::string, std::string> failed_;   // bob name -> why it isn't bound
    std::map<std::string, std::string> records_;  // record USR -> bob name
    std::map<std::string, std::string> recordTypedefs_;  // record USR -> the typedef that names it
    std::set<std::string> functionAliases_;
    std::set<std::string> handles_;  // used as `H?`
    // While a field's type is mapped: the name an unnamed struct or union there gets
    // (`LARGE_INTEGER_u` for LARGE_INTEGER's `struct { … } u;`).
    std::string anonymousName_;

    std::map<std::string, std::vector<std::string>> messages_;  // library -> message declarations
    std::map<std::string, std::vector<std::string>> bound_;     // library -> functions bound
};

void Importer::declare(const std::string& name, const std::string& text, bool isRecord)
{
    if (declared_.insert(name).second) {
        declarations_.push_back(text);
        ++(isRecord ? result_.recordCount : result_.typeCount);
    }
}

bool Importer::parse(const std::string& tail)
{
    std::vector<std::string> arguments = {"-x", "c", "-std=c17", "--target=x86_64-pc-windows-msvc", "-fms-extensions", "-fms-compatibility"};
    for (const std::string& define : manifest_.defines) {
        arguments.push_back("-D" + define);
    }
    arguments.insert(arguments.end(), manifest_.arguments.begin(), manifest_.arguments.end());
    std::vector<const char*> argv;
    for (const std::string& argument : arguments) {
        argv.push_back(argument.c_str());
    }
    source_.clear();
    for (const std::string& header : manifest_.headers) {
        source_ += "#include <" + header + ">\n";
    }
    headerLines_ = static_cast<int>(manifest_.headers.size());
    source_ += tail;
    CXUnsavedFile file{"bobimport.c", source_.c_str(), static_cast<unsigned long>(source_.size())};
    if (unit_ != nullptr) {
        clang_disposeTranslationUnit(unit_);
        unit_ = nullptr;
    }
    unsigned options = CXTranslationUnit_DetailedPreprocessingRecord | CXTranslationUnit_SkipFunctionBodies | CXTranslationUnit_KeepGoing;
    CXErrorCode code = clang_parseTranslationUnit2(index_, "bobimport.c", argv.data(), static_cast<int>(argv.size()), &file, 1, options, &unit_);
    if (code != CXError_Success || unit_ == nullptr) {
        result_.errors.push_back("clang couldn't parse the headers (libclang error " + std::to_string(static_cast<int>(code)) + ")");
        return false;
    }
    bool ok = true;
    unsigned count = clang_getNumDiagnostics(unit_);
    for (unsigned i = 0; i < count; ++i) {
        CXDiagnostic diagnostic = clang_getDiagnostic(unit_, i);
        if (clang_getDiagnosticSeverity(diagnostic) >= CXDiagnostic_Error) {
            CXFile where = nullptr;
            unsigned line = 0;
            clang_getSpellingLocation(clang_getDiagnosticLocation(diagnostic), &where, &line, nullptr, nullptr);
            std::string fileName = where != nullptr ? take(clang_getFileName(where)) : "";
            // Our own evaluation lines may fail for macros that aren't constants; those are notes later.
            bool ours = fileName == "bobimport.c" && static_cast<int>(line) > headerLines_;
            if (!ours) {
                result_.errors.push_back(take(clang_formatDiagnostic(diagnostic, clang_defaultDiagnosticDisplayOptions())));
                ok = false;
            }
        }
        clang_disposeDiagnostic(diagnostic);
    }
    return ok;
}

void Importer::collectNames()
{
    auto visit = [](CXCursor cursor, CXCursor, CXClientData data) {
        auto* self = static_cast<Importer*>(data);
        CXCursorKind kind = clang_getCursorKind(cursor);
        if (kind == CXCursor_TypedefDecl) {
            CXType canonical = clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(cursor));
            std::string name = spelling(cursor);
            if (canonical.kind == CXType_Record && startsUpper(name)) {
                CXCursor record = clang_getTypeDeclaration(canonical);
                CXCursor definition = clang_getCursorDefinition(record);
                self->recordTypedefs_.emplace(usr(clang_Cursor_isNull(definition) ? record : definition), name);
            }
        }
        else if (kind == CXCursor_MacroDefinition && clang_Cursor_isMacroFunctionLike(cursor) == 0) {
            std::string name = spelling(cursor);
            if (anyMatch(self->manifest_.constants, name)) {
                self->macroNames_.push_back(name);
            }
        }
        else if (kind == CXCursor_EnumDecl) {
            clang_visitChildren(
                cursor,
                [](CXCursor child, CXCursor, CXClientData inner) {
                    auto* importer = static_cast<Importer*>(inner);
                    if (clang_getCursorKind(child) == CXCursor_EnumConstantDecl) {
                        std::string name = spelling(child);
                        if (anyMatch(importer->manifest_.constants, name)) {
                            importer->enumConstants_.push_back({name, child});
                        }
                    }
                    return CXChildVisit_Continue;
                },
                self);
        }
        return CXChildVisit_Continue;
    };
    clang_visitChildren(clang_getTranslationUnitCursor(unit_), visit, this);
    std::set<std::string> seen;
    std::vector<std::string> unique;
    for (const std::string& name : macroNames_) {
        if (seen.insert(name).second) {
            unique.push_back(name);
        }
    }
    macroNames_ = std::move(unique);
}

// Each macro becomes `static const __auto_type v = (NAME);` (and a cast for pointer
// values), which clang evaluates exactly: no expression parser of our own.
void Importer::evaluateConstants()
{
    std::set<std::string> done;
    for (const auto& [name, cursor] : enumConstants_) {
        if (!done.insert(name).second) {
            continue;
        }
        CXType type = clang_getEnumDeclIntegerType(clang_getCursorSemanticParent(cursor));
        const char* base = builtinName(clang_getCanonicalType(type).kind);
        bool isUnsigned = base != nullptr && base[0] == 'u';
        std::string value = isUnsigned ? std::to_string(clang_getEnumConstantDeclUnsignedValue(cursor)) : std::to_string(clang_getEnumConstantDeclValue(cursor));
        constants_.push_back({name, " := " + value});
    }
    std::vector<std::string> macros;
    for (const std::string& name : macroNames_) {
        if (done.count(name) == 0) {
            macros.push_back(name);
        }
    }
    if (macros.empty()) {
        return;
    }
    std::string tail;
    for (size_t i = 0; i < macros.size(); ++i) {
        tail += "static const __auto_type bob_value_" + std::to_string(i) + " = (" + macros[i] + ");\n";
        tail += "static const unsigned long long bob_word_" + std::to_string(i) + " = (unsigned long long)(" + macros[i] + ");\n";
    }
    if (!parse(tail)) {
        return;
    }
    std::map<std::string, CXCursor> variables;
    clang_visitChildren(
        clang_getTranslationUnitCursor(unit_),
        [](CXCursor cursor, CXCursor, CXClientData data) {
            if (clang_getCursorKind(cursor) == CXCursor_VarDecl) {
                std::string name = spelling(cursor);
                if (name.rfind("bob_", 0) == 0) {
                    (*static_cast<std::map<std::string, CXCursor>*>(data))[name] = cursor;
                }
            }
            return CXChildVisit_Continue;
        },
        &variables);
    for (size_t i = 0; i < macros.size(); ++i) {
        auto value = variables.find("bob_value_" + std::to_string(i));
        if (value == variables.end()) {
            result_.notes.push_back("constant '" + macros[i] + "' isn't a value clang can evaluate");
            continue;
        }
        CXType type = clang_getCanonicalType(clang_getCursorType(value->second));
        if (type.kind == CXType_Pointer) {
            auto word = variables.find("bob_word_" + std::to_string(i));
            CXEvalResult result = word != variables.end() ? clang_Cursor_Evaluate(word->second) : nullptr;
            if (result == nullptr || clang_EvalResult_getKind(result) != CXEval_Int) {
                result_.notes.push_back("constant '" + macros[i] + "' is a pointer clang can't evaluate to an address");
            }
            else {
                constants_.push_back({macros[i], " := " + std::to_string(clang_EvalResult_getAsUnsigned(result))});
            }
            if (result != nullptr) {
                clang_EvalResult_dispose(result);
            }
            continue;
        }
        const char* base = builtinName(type.kind);
        CXEvalResult result = clang_Cursor_Evaluate(value->second);
        if (base == nullptr || result == nullptr) {
            result_.notes.push_back("constant '" + macros[i] + "' is a '" + typeSpelling(type) + "', which isn't bound");
        }
        else if (clang_EvalResult_getKind(result) == CXEval_Int) {
            std::string number = clang_EvalResult_isUnsignedInt(result) != 0 ? std::to_string(clang_EvalResult_getAsUnsigned(result))
                                                                            : std::to_string(clang_EvalResult_getAsLongLong(result));
            if (std::string(base) == "bool") {
                constants_.push_back({macros[i], std::string(": bool := ") + (number == "0" ? "false" : "true")});
            }
            else {
                constants_.push_back({macros[i], " := " + number});
            }
        }
        else if (clang_EvalResult_getKind(result) == CXEval_Float) {
            char text[48];
            std::snprintf(text, sizeof(text), "%.17g", clang_EvalResult_getAsDouble(result));
            std::string number = text;
            if (number.find_first_of(".en") == std::string::npos) {
                number += ".0";
            }
            constants_.push_back({macros[i], " := " + number});
        }
        else {
            result_.notes.push_back("constant '" + macros[i] + "' isn't a number");
        }
        if (result != nullptr) {
            clang_EvalResult_dispose(result);
        }
    }
    result_.constantCount = static_cast<int>(constants_.size());
}

bool Importer::isHandle(const std::string& name, CXType canonical) const
{
    if (canonical.kind != CXType_Pointer) {
        return false;
    }
    CXType pointee = clang_getCanonicalType(clang_getPointeeType(canonical));
    // DECLARE_HANDLE: `struct HWND__ { int unused; }; typedef struct HWND__* HWND;`
    if (pointee.kind == CXType_Record) {
        std::string tag = spelling(clang_getTypeDeclaration(pointee));
        return tag.size() > 2 && tag.compare(tag.size() - 2, 2, "__") == 0;
    }
    // HANDLE, HGDIOBJ, HMODULE …: void pointers named as handles.
    return pointee.kind == CXType_Void && name.size() > 1 && name[0] == 'H' && std::isupper(static_cast<unsigned char>(name[1])) != 0;
}

// 16 for `const wchar_t*` (LPCWSTR), 8 for `const char*` (LPCSTR), else 0. Byte and
// WORD pointers (`const unsigned char*`, `const WORD*`) are data, not text. In C,
// wchar_t is a typedef of unsigned short, so text is told apart by the typedef names.
int Importer::cStringKind(CXType type) const
{
    CXType canonical = clang_getCanonicalType(type);
    if (canonical.kind != CXType_Pointer || clang_isConstQualifiedType(clang_getPointeeType(canonical)) == 0) {
        return 0;
    }
    CXType pointer = type;
    while (pointer.kind != CXType_Pointer) {
        if (pointer.kind == CXType_Elaborated) {
            pointer = clang_Type_getNamedType(pointer);
        }
        else if (pointer.kind == CXType_Typedef) {
            pointer = clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(pointer));
        }
        else {
            return 0;
        }
    }
    CXType pointee = clang_getPointeeType(pointer);
    CXTypeKind base = clang_getCanonicalType(pointee).kind;
    if (base == CXType_Char_S || base == CXType_Char_U) {
        return 8;
    }
    if (base == CXType_WChar) {
        return 16;
    }
    for (CXType step = pointee; step.kind == CXType_Typedef || step.kind == CXType_Elaborated;) {
        if (step.kind == CXType_Elaborated) {
            step = clang_Type_getNamedType(step);
            continue;
        }
        std::string name = spelling(clang_getTypeDeclaration(step));
        if (name == "wchar_t" || name == "WCHAR") {
            return 16;
        }
        step = clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(step));
    }
    return 0;
}

bool Importer::mapFunctionType(CXType function, std::string& out, std::string& why)
{
    if (function.kind == CXType_FunctionNoProto) {
        why = "a function pointer without a prototype";
        return false;
    }
    if (clang_isFunctionTypeVariadic(function) != 0) {
        why = "a variadic function pointer";
        return false;
    }
    std::string text = "cFunction {";
    int count = clang_getNumArgTypes(function);
    for (int i = 0; i < count; ++i) {
        std::string param;
        if (!mapType(clang_getArgType(function, static_cast<unsigned>(i)), param, why)) {
            return false;
        }
        text += (i == 0 ? " " : ", ") + param;
    }
    CXType result = clang_getResultType(function);
    if (clang_getCanonicalType(result).kind != CXType_Void) {
        std::string resultType;
        if (!mapType(result, resultType, why)) {
            return false;
        }
        text += " -> " + resultType;
    }
    out = text + " }";
    return true;
}

bool Importer::mapTypedef(CXType type, std::string& out, std::string& why)
{
    CXCursor decl = clang_getTypeDeclaration(type);
    std::string name = spelling(decl);
    auto failure = failed_.find(name);
    if (failure != failed_.end()) {
        why = failure->second;
        return false;
    }
    if (declared_.count(name) != 0) {
        out = functionAliases_.count(name) != 0 ? "[" + name + "]?" : handles_.count(name) != 0 ? name + "?" : name;
        return true;
    }
    CXType canonical = clang_getCanonicalType(type);
    if (canonical.kind == CXType_Record) {
        return mapRecord(clang_getTypeDeclaration(canonical), name, out, why);
    }
    if (!startsUpper(name)) {
        return mapType(clang_getTypedefDeclUnderlyingType(decl), out, why);
    }
    // Handles are opaque, and nullable wherever C uses them (the headers don't say where
    // NULL is allowed). `typedef HINSTANCE HMODULE;` stays the same handle, as in C.
    if (isHandle(name, canonical)) {
        CXType underlying = clang_getTypedefDeclUnderlyingType(decl);
        if (underlying.kind == CXType_Elaborated) {
            underlying = clang_Type_getNamedType(underlying);
        }
        std::string base;
        if (underlying.kind == CXType_Typedef && isHandle(spelling(clang_getTypeDeclaration(underlying)), canonical) && mapTypedef(underlying, base, why)) {
            handles_.insert(name);
            declare(name, "@[alias] type " + name + " := " + base.substr(0, base.size() - 1) + ";");
            out = name + "?";
            return true;
        }
        handles_.insert(name);
        declare(name, "type " + name + " := opaque;");
        out = name + "?";
        return true;
    }
    CXType base = canonical.kind == CXType_Enum ? clang_getCanonicalType(clang_getEnumDeclIntegerType(clang_getTypeDeclaration(canonical))) : canonical;
    if (const char* builtin = builtinName(base.kind)) {
        declare(name, "@[alias] type " + name + " := " + builtin + ";");
        out = name;
        return true;
    }
    if (canonical.kind == CXType_Pointer) {
        CXType pointee = clang_getCanonicalType(clang_getPointeeType(canonical));
        if (pointee.kind == CXType_FunctionProto || pointee.kind == CXType_FunctionNoProto) {
            std::string function;
            CXType underlying = clang_getTypedefDeclUnderlyingType(decl);
            CXType sugared = underlying.kind == CXType_Pointer ? sugaredFunction(clang_getPointeeType(underlying)) : pointee;
            if (!mapFunctionType(sugared, function, why)) {
                failed_[name] = why;
                return false;
            }
            functionAliases_.insert(name);
            declare(name, "@[alias] type " + name + " := " + function + ";");
            out = "[" + name + "]?";
            return true;
        }
    }
    // Pointer typedefs (LPRECT, LPCWSTR) and the like: spelled out where they're used.
    return mapType(clang_getTypedefDeclUnderlyingType(decl), out, why);
}

bool Importer::mapRecord(CXCursor decl, const std::string& preferred, std::string& out, std::string& why)
{
    CXCursor definition = clang_getCursorDefinition(decl);
    CXCursor record = clang_Cursor_isNull(definition) ? decl : definition;
    std::string key = usr(record);
    auto known = records_.find(key);
    if (known != records_.end()) {
        auto failure = failed_.find(known->second);
        if (failure != failed_.end()) {
            why = failure->second;
            return false;
        }
        out = known->second;
        return true;
    }
    std::string tag = spelling(record);
    // `typedef struct tagMSG { … } MSG;`: named MSG wherever it's reached from.
    auto typedefName = recordTypedefs_.find(key);
    std::string name = startsUpper(preferred) && recordTypedefs_.count(key) == 0 ? preferred
                       : typedefName != recordTypedefs_.end()                      ? typedefName->second
                                                                                   : capitalized(tag);
    bool isUnion = clang_getCursorKind(record) == CXCursor_UnionDecl;
    if (clang_Cursor_isAnonymous(record) != 0 && clang_Cursor_isAnonymousRecordDecl(record) == 0 && !anonymousName_.empty() &&
        typedefName == recordTypedefs_.end()) {
        name = anonymousName_;
    }
    if (name.empty() || clang_Cursor_isAnonymousRecordDecl(record) != 0) {
        why = "an anonymous struct";
        return false;
    }
    if (clang_Cursor_isNull(definition)) {
        why = "'" + name + "' is only declared, never defined";
        return false;
    }
    records_[key] = name;
    out = name;

    std::vector<CXCursor> fields;
    clang_Type_visitFields(
        clang_getCursorType(record),
        [](CXCursor field, CXClientData data) {
            static_cast<std::vector<CXCursor>*>(data)->push_back(field);
            return CXVisit_Continue;
        },
        &fields);
    CXType recordType = clang_getCursorType(record);
    std::string body;
    std::set<std::string> fieldNames;
    uint64_t natural = 0;
    uint64_t packed = 0;
    uint64_t largest = 1;
    bool naturalFits = true;
    bool packedFits = true;
    // The open bit-field unit (MSVC: bit-fields share one while the type size matches and they fit).
    bool unitOpen = false;
    uint64_t unitStart = 0;
    uint64_t unitSize = 0;
    uint64_t unitUsed = 0;
    for (size_t i = 0; i < fields.size(); ++i) {
        CXCursor field = fields[i];
        std::string fieldName = spelling(field);
        bool bitField = clang_Cursor_isBitField(field) != 0;
        if (bitField && isUnion) {
            why = "'" + name + "' is a union with a bit-field ('" + fieldName + "'), which bob doesn't spell";
            failed_[name] = why;
            return false;
        }
        CXCursor fieldTypeDecl = clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(field)));
        if (clang_Cursor_isAnonymousRecordDecl(fieldTypeDecl) != 0) {
            fieldName.clear();
        }
        if (fieldName.empty() && isUnion) {
            // LARGE_INTEGER's nameless `struct { … };` beside its named twin `u`: left out,
            // and the size check below catches a union it would have made larger.
            continue;
        }
        if (fieldName.empty()) {
            why = "'" + name + "' has an anonymous member (a nested union or struct)";
            failed_[name] = why;
            return false;
        }
        CXType fieldType = clang_getCursorType(field);
        std::string mapped;
        std::string savedAnonymous = anonymousName_;
        anonymousName_ = name + "_" + fieldName;
        bool fieldMapped = mapType(fieldType, mapped, why);
        anonymousName_ = savedAnonymous;
        if (!fieldMapped) {
            why = "field '" + fieldName + "' of '" + name + "': " + why;
            failed_[name] = why;
            return false;
        }
        auto size = static_cast<uint64_t>(clang_Type_getSizeOf(fieldType));
        auto alignment = static_cast<uint64_t>(clang_Type_getAlignOf(fieldType));
        auto bitPosition = static_cast<uint64_t>(clang_Type_getOffsetOf(recordType, fieldName.c_str()));
        auto offset = bitPosition / 8;
        largest = alignment > largest ? alignment : largest;
        std::string bobField = bobName(fieldName, i);
        while (!fieldNames.insert(bobField).second) {
            bobField += "_";
        }
        if (bitField) {
            auto width = static_cast<uint64_t>(clang_getFieldDeclBitWidth(field));
            uint64_t expected = 0;
            if (unitOpen && unitSize == size && unitUsed + width <= size * 8) {
                expected = unitStart * 8 + unitUsed;
                unitUsed += width;
            }
            else {
                natural = alignUp(natural, alignment);
                unitStart = natural;
                unitSize = size;
                unitUsed = width;
                unitOpen = true;
                expected = natural * 8;
                natural += size;
            }
            naturalFits = naturalFits && width > 0 && expected == bitPosition;
            packedFits = false;
            body += " @[bits: " + std::to_string(width) + "] " + bobField + ": " + mapped + ";";
            continue;
        }
        unitOpen = false;
        if (isUnion) {
            naturalFits = naturalFits && offset == 0;
            natural = size > natural ? size : natural;
        }
        else {
            natural = alignUp(natural, alignment);
            naturalFits = naturalFits && natural == offset;
            packedFits = packedFits && packed == offset;
            natural = offset + size;
            packed = offset + size;
        }
        body += " " + bobField + ": " + mapped + ";";
    }
    auto recordAlign = static_cast<uint64_t>(clang_Type_getAlignOf(recordType));
    auto recordSize = static_cast<uint64_t>(clang_Type_getSizeOf(recordType));
    std::string attributes;
    if (isUnion) {
        if (!naturalFits || recordAlign < largest || body.empty()) {
            why = "'" + name + "' is a union bob can't spell (packed, or no named fields)";
            failed_[name] = why;
            return false;
        }
        attributes = recordAlign > largest ? "@[union, align: " + std::to_string(recordAlign) + "] " : "@[union] ";
        uint64_t expected = alignUp(natural, recordAlign);
        if (expected != recordSize) {
            why = "'" + name + "' is " + std::to_string(recordSize) + " bytes in C, not the " + std::to_string(expected) + " its named fields need";
            failed_[name] = why;
            return false;
        }
        declare(name, attributes + "record " + name + " {" + body + " }", true);
        return true;
    }
    if (!naturalFits && packedFits) {
        attributes = "@[packed] ";
    }
    else if (!naturalFits) {
        why = "'" + name + "' has a layout bob can't spell (fields at unusual offsets)";
        failed_[name] = why;
        return false;
    }
    else if (recordAlign > largest) {
        attributes = "@[align: " + std::to_string(recordAlign) + "] ";
    }
    uint64_t expected = attributes == "@[packed] " ? packed : alignUp(natural, recordAlign > largest ? recordAlign : largest);
    if (expected != recordSize) {
        why = "'" + name + "' is " + std::to_string(recordSize) + " bytes in C, not the " + std::to_string(expected) + " its fields add up to";
        failed_[name] = why;
        return false;
    }
    declare(name, attributes + "record " + name + " {" + body + " }", true);
    return true;
}

bool Importer::mapType(CXType type, std::string& out, std::string& why)
{
    switch (type.kind) {
    case CXType_Elaborated:
        return mapType(clang_Type_getNamedType(type), out, why);
    case CXType_Typedef:
        return mapTypedef(type, out, why);
    case CXType_Pointer: {
        CXType pointee = clang_getPointeeType(type);
        CXType canonical = clang_getCanonicalType(pointee);
        if (canonical.kind == CXType_Void) {
            out = "uint64";
            return true;
        }
        if (canonical.kind == CXType_FunctionProto || canonical.kind == CXType_FunctionNoProto) {
            std::string function;
            if (!mapFunctionType(sugaredFunction(pointee), function, why)) {
                return false;
            }
            out = "[" + function + "]?";
            return true;
        }
        // A pointer to a struct that's only declared: an opaque address.
        if (canonical.kind == CXType_Record && clang_Cursor_isNull(clang_getCursorDefinition(clang_getTypeDeclaration(canonical)))) {
            out = "uint64";
            return true;
        }
        std::string inner;
        if (!mapType(pointee, inner, why)) {
            return false;
        }
        out = "[pointer to: " + grouped(inner) + "]?";
        return true;
    }
    case CXType_ConstantArray: {
        std::string element;
        if (!mapType(clang_getArrayElementType(type), element, why)) {
            return false;
        }
        long long size = clang_getArraySize(type);
        if (size <= 0) {
            why = "an empty array";
            return false;
        }
        out = "array of: " + grouped(element) + " by: [0 to: " + std::to_string(size - 1) + "]";
        return true;
    }
    case CXType_Record:
        return mapRecord(clang_getTypeDeclaration(type), "", out, why);
    case CXType_Enum:
        return mapType(clang_getEnumDeclIntegerType(clang_getTypeDeclaration(type)), out, why);
    default:
        if (const char* builtin = builtinName(type.kind)) {
            out = builtin;
            return true;
        }
        why = "a '" + typeSpelling(type) + "', which has no bob equivalent yet";
        return false;
    }
}

void Importer::bindFunctions()
{
    std::map<std::string, CXCursor> functions;
    clang_visitChildren(
        clang_getTranslationUnitCursor(unit_),
        [](CXCursor cursor, CXCursor, CXClientData data) {
            if (clang_getCursorKind(cursor) == CXCursor_FunctionDecl) {
                auto& found = *static_cast<std::map<std::string, CXCursor>*>(data);
                found.emplace(spelling(cursor), cursor);
            }
            return CXChildVisit_Continue;
        },
        &functions);
    for (const ImportLibrary& library : manifest_.libraries) {
        for (const std::string& pattern : library.functions) {
            bool matched = false;
            for (const auto& [name, cursor] : functions) {
                if (!matchesPattern(pattern, name)) {
                    continue;
                }
                matched = true;
                auto& bound = bound_[library.name];
                if (std::find(bound.begin(), bound.end(), name) != bound.end()) {
                    continue;
                }
                CXType type = clang_getCursorType(cursor);
                if (clang_isFunctionTypeVariadic(type) != 0) {
                    result_.notes.push_back("function '" + name + "' takes a variable number of arguments, so it isn't bound: declare one binding per use with the arguments it passes, as '@[extern: \"C\", symbol: \"" + name + "\", variadic: <fixed count>]'");
                    continue;
                }
                int count = clang_Cursor_getNumArguments(cursor);
                std::vector<std::string> types;
                std::string why;
                bool ok = true;
                // `const wchar_t*` parameters take strings, converted at the call; `const char*`
                // ones too when there are no wide ones (a message has one encoding).
                bool keepPointers = std::any_of(manifest_.rawStrings.begin(), manifest_.rawStrings.end(),
                                                [&](const std::string& rawPattern) { return matchesPattern(rawPattern, name); });
                std::vector<int> kinds;
                for (int i = 0; i < count; ++i) {
                    kinds.push_back(keepPointers ? 0 : cStringKind(clang_getCursorType(clang_Cursor_getArgument(cursor, static_cast<unsigned>(i)))));
                }
                bool wide = std::find(kinds.begin(), kinds.end(), 16) != kinds.end();
                int stringKind = wide ? 16 : 8;
                for (int i = 0; i < count && ok; ++i) {
                    std::string param;
                    if (kinds[static_cast<size_t>(i)] == stringKind) {
                        param = "string?";
                    }
                    else {
                        ok = mapType(clang_getCursorType(clang_Cursor_getArgument(cursor, static_cast<unsigned>(i))), param, why);
                    }
                    types.push_back(param);
                }
                std::string resultType;
                CXType result = clang_getResultType(type);
                if (ok && clang_getCanonicalType(result).kind != CXType_Void) {
                    ok = mapType(result, resultType, why);
                }
                if (!ok) {
                    result_.notes.push_back("function '" + name + "': " + why);
                    continue;
                }
                // Labels: the C parameter names without their Hungarian prefixes, unless that makes two alike.
                std::vector<std::string> raw;
                for (int i = 0; i < count; ++i) {
                    raw.push_back(spelling(clang_Cursor_getArgument(cursor, static_cast<unsigned>(i))));
                }
                std::vector<std::string> labels;
                for (int pass = 0; pass < 2; ++pass) {
                    labels.clear();
                    std::set<std::string> seen;
                    bool unique = true;
                    for (size_t i = 0; i < raw.size(); ++i) {
                        std::string label = bobName(pass == 0 ? withoutPrefix(raw[i]) : raw[i], i);
                        while (!seen.insert(label).second) {
                            unique = false;
                            label += std::to_string(i);
                        }
                        labels.push_back(label);
                    }
                    if (unique) {
                        break;
                    }
                }
                std::string message = "@[extern: \"C\", symbol: \"" + name + "\"" + (wide ? ", strings: utf16" : "") + "] msg " + name;
                for (size_t i = 0; i < types.size(); ++i) {
                    message += i == 0 ? ": " + labels[i] + ":" + grouped(types[i]) : " " + labels[i] + ": " + labels[i] + ":" + grouped(types[i]);
                }
                if (!resultType.empty()) {
                    message += " -> " + resultType;
                }
                messages_[library.name].push_back(message + ";");
                bound.push_back(name);
                ++result_.functionCount;
            }
            if (!matched) {
                result_.errors.push_back("library '" + library.name + "': no function in the headers matches '" + pattern + "'");
            }
        }
    }
}

void Importer::bindTypes()
{
    for (const std::string& pattern : manifest_.types) {
        bool matched = false;
        std::vector<CXCursor> cursors;
        clang_visitChildren(
            clang_getTranslationUnitCursor(unit_),
            [](CXCursor cursor, CXCursor, CXClientData data) {
                CXCursorKind kind = clang_getCursorKind(cursor);
                if (kind == CXCursor_TypedefDecl || kind == CXCursor_StructDecl) {
                    static_cast<std::vector<CXCursor>*>(data)->push_back(cursor);
                }
                return CXChildVisit_Continue;
            },
            &cursors);
        std::set<std::string> done;
        for (CXCursor cursor : cursors) {
            std::string name = spelling(cursor);
            if (name.empty() || !matchesPattern(pattern, name) || !done.insert(name).second) {
                continue;
            }
            matched = true;
            std::string out;
            std::string why;
            bool ok = clang_getCursorKind(cursor) == CXCursor_TypedefDecl ? mapType(clang_getCursorType(cursor), out, why) : mapRecord(cursor, "", out, why);
            if (!ok) {
                result_.notes.push_back("type '" + name + "': " + why);
            }
        }
        if (!matched) {
            result_.errors.push_back("no type in the headers matches '" + pattern + "'");
        }
    }
}

void Importer::write()
{
    std::ostringstream out;
    out << "# Generated by bobimport from " << manifestName_ << " (design §6.9). Don't edit it: change the manifest and run bobimport again.\n";
    // bobc makes each import library from the .def beside the module, and programs that
    // import the module link them through its interface.
    std::string links;
    for (const ImportLibrary& library : manifest_.libraries) {
        auto bound = bound_.find(library.name);
        if (bound != bound_.end() && !bound->second.empty()) {
            links += (links.empty() ? "" : ", ") + library.name;
        }
    }
    if (!links.empty()) {
        out << "@[links: \"" << links << "\"] ";
    }
    out << "module " << manifest_.module << ", " << manifest_.version << "\n{\n    interface {\n";
    for (const std::string& declaration : declarations_) {
        out << "        " << declaration << "\n";
    }
    for (const auto& [name, value] : constants_) {
        out << "        @[constant] " << name << value << ";\n";
    }
    for (const ImportLibrary& library : manifest_.libraries) {
        auto messages = messages_.find(library.name);
        ImportedLibrary imported;
        imported.name = library.name;
        imported.className = capitalized(library.name);
        imported.functions = bound_[library.name];
        imported.defText = "LIBRARY " + library.name + ".dll\nEXPORTS\n";
        for (const std::string& function : imported.functions) {
            imported.defText += "    " + function + "\n";
        }
        result_.libraries.push_back(imported);
        if (messages == messages_.end()) {
            continue;
        }
        out << "        class " << imported.className << " {\n";
        for (const std::string& message : messages->second) {
            out << "            " << message << "\n";
        }
        out << "        }\n";
    }
    out << "    }\n}\n";
    result_.moduleSource = out.str();
}

void Importer::run()
{
    index_ = clang_createIndex(0, 0);
    if (parse("")) {
        collectNames();
        bindFunctions();
        bindTypes();
        evaluateConstants();
        for (const std::string& pattern : manifest_.constants) {
            bool matched = false;
            for (const std::string& name : macroNames_) {
                matched = matched || matchesPattern(pattern, name);
            }
            for (const auto& [name, cursor] : enumConstants_) {
                matched = matched || matchesPattern(pattern, name);
            }
            if (!matched) {
                result_.errors.push_back("no constant in the headers matches '" + pattern + "'");
            }
        }
        write();
    }
    if (unit_ != nullptr) {
        clang_disposeTranslationUnit(unit_);
    }
    clang_disposeIndex(index_);
}

}

ImportResult importHeaders(const ImportManifest& manifest, const std::string& manifestName)
{
    ImportResult result;
    Importer importer(manifest, manifestName, result);
    importer.run();
    return result;
}

}
