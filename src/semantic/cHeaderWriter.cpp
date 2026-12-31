// The C header of a bob DLL (design §6.9): its exports and the C types they use.

#include "analyzer.h"
#include "layout.h"

#include <cctype>
#include <map>
#include <set>
#include <sstream>

namespace bob::sema {

namespace {

const std::set<std::string> cKeywords = {
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern", "float", "for",
    "goto", "if", "inline", "int", "long", "register", "restrict", "return", "short", "signed", "sizeof", "static", "struct",
    "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "bool", "true", "false", "class", "new", "delete",
    "this", "template", "namespace", "operator", "private", "protected", "public", "virtual", "friend", "throw", "try", "catch",
};

std::string cName(const std::string& name)
{
    return cKeywords.count(name) != 0 ? name + "_" : name;
}

bool isOwnExport(const MessageInfo& message)
{
    return message.externC && !message.externImport && !message.imported && message.origin.module == nullptr && !message.cSymbol.empty();
}

class CHeaderWriter {
public:
    CHeaderWriter(const ast::Unit* unit, const SemanticModel& model, TargetSystem target) : unit_(unit), model_(model), target_(target) {}

    std::string run()
    {
        std::string api = unit_->name;
        for (char& c : api) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        api += "_API";
        std::ostringstream functions;
        for (const auto& message : model_.messages) {
            if (!isOwnExport(*message)) {
                continue;
            }
            std::string params;
            for (const LocalInfo* param : message->params) {
                params += (params.empty() ? "" : ", ") + declarator(param->type, cName(param->name));
            }
            const Type* result = message->returnType;
            functions << api << " " << (result == nullptr || result->kind == TypeKind::voidType ? "void" : spell(result)) << " "
                      << message->cSymbol << "(" << (params.empty() ? "void" : params) << ");\n";
        }

        std::ostringstream out;
        out << "/* The C interface of " << sharedLibraryName(target_, unit_->name) << ", written by bobc from " << unit_->name
            << ".bob. Don't edit it: rebuild the DLL instead. */\n"
            << "#pragma once\n\n#include <stdbool.h>\n#include <stdint.h>\n\n"
            << "#ifndef " << api << "\n#define " << api << (target_ == TargetSystem::windows ? " __declspec(dllimport)" : "") << "\n#endif\n"
            << "#ifdef __cplusplus\n#define BOB_ALIGN(n) alignas(n)\nextern \"C\" {\n#else\n#define BOB_ALIGN(n) _Alignas(n)\n#endif\n\n"
            << types_.str() << (types_.str().empty() ? "" : "\n") << functions.str()
            << "\n#ifdef __cplusplus\n}\n#endif\n";
        return out.str();
    }

private:
    std::string declarator(const Type* type, const std::string& name)
    {
        const Type* t = canonical(type);
        if (t->kind == TypeKind::fixedArray) {
            return declarator(t->inner, name + "[" + std::to_string(t->count) + "]");
        }
        return spell(type) + " " + name;
    }

    std::string integerName(uint32_t bits, bool isSigned) const
    {
        return std::string(isSigned ? "int" : "uint") + std::to_string(bits) + "_t";
    }

    // The C spelling of `type`, declaring the types it needs first.
    std::string spell(const Type* type)
    {
        const Type* t = canonical(type);
        if (t->distinctOf != nullptr && !t->name.empty()) {
            if (declared_.insert(t).second) {
                types_ << "typedef " << spell(t->distinctOf) << " " << t->name << ";\n";
            }
            return t->name;
        }
        switch (t->kind) {
        case TypeKind::boolType:
            return "bool";
        case TypeKind::integer:
            return integerName(t->bits, t->isSigned);
        case TypeKind::real:
            return t->bits == 32 ? "float" : "double";
        case TypeKind::character:
            return "uint32_t";
        case TypeKind::subrange:
            return spell(t->inner);
        case TypeKind::enumType:
            return spellEnum(t);
        case TypeKind::payloadEnum:
            return spellPayloadEnum(t);
        case TypeKind::record:
            declareRecord(t->record);
            return t->record->name;
        case TypeKind::pointer:
            return (t->isVolatile ? "volatile " : "") + spell(t->inner) + "*";
        case TypeKind::optional:
            return spell(t->inner);
        case TypeKind::opaque:
            if (t->name.empty()) {
                return "void*";
            }
            if (declared_.insert(t).second) {
                types_ << "typedef void* " << t->name << ";\n";
            }
            return t->name;
        case TypeKind::cFunction:
            return spellFunction(t);
        default:
            return "void* /* " + typeName(t) + " */";
        }
    }

    std::string spellEnum(const Type* t)
    {
        const EnumInfo* info = t->enumInfo;
        if (declared_.insert(t).second) {
            types_ << "typedef " << integerName(t->bits, t->isSigned) << " " << info->name << ";\n";
            types_ << "enum {";
            for (size_t i = 0; i < info->members.size(); ++i) {
                uint64_t bits = info->members[i].value;
                std::string value = std::to_string(bits);
                if (t->isSigned && t->bits < 64 && (bits >> (t->bits - 1)) != 0) {
                    value = std::to_string(static_cast<int64_t>(bits | ~((uint64_t{1} << t->bits) - 1)));
                }
                else if (t->isSigned && t->bits == 64) {
                    value = std::to_string(static_cast<int64_t>(bits));
                }
                types_ << (i == 0 ? " " : ", ") << info->name << "_" << info->members[i].name << " = " << value;
            }
            types_ << " };\n";
        }
        return info->name;
    }

    // `{ tag, union of payloads }`, the tag values named `Enum_member` as for other enums.
    std::string spellPayloadEnum(const Type* t)
    {
        const EnumInfo* info = t->enumInfo;
        if (!declared_.insert(t).second) {
            return info->name;
        }
        std::string body;
        for (const EnumMemberInfo& member : info->members) {
            if (member.payload != nullptr) {
                body += "        " + declarator(member.payload, cName(member.name)) + ";\n";
            }
        }
        types_ << "typedef struct " << info->name << " {\n    " << integerName(t->bits, false) << " tag;\n    union {\n"
               << body << "    } payload;\n} " << info->name << ";\n";
        types_ << "enum {";
        for (size_t i = 0; i < info->members.size(); ++i) {
            types_ << (i == 0 ? " " : ", ") << info->name << "_" << info->members[i].name << " = " << info->members[i].ordinal;
        }
        types_ << " };\n";
        return info->name;
    }

    std::string spellFunction(const Type* t)
    {
        auto known = functionNames_.find(t);
        if (known != functionNames_.end()) {
            return known->second;
        }
        std::string params;
        for (const Type* param : t->params) {
            params += (params.empty() ? "" : ", ") + spell(param);
        }
        std::string result = t->result == nullptr || t->result->kind == TypeKind::voidType ? "void" : spell(t->result);
        // `type Op := cFunction { … }` names it; a structural one gets a name of its own.
        std::string name;
        for (const auto& named : model_.namedTypes) {
            if (named->type != nullptr && canonical(named->type) == t && named->origin.module == nullptr) {
                name = named->name;
                break;
            }
        }
        if (name.empty()) {
            name = unit_->name + "Function" + std::to_string(++functionCount_);
        }
        functionNames_[t] = name;
        types_ << "typedef " << result << " (*" << name << ")(" << (params.empty() ? "void" : params) << ");\n";
        return name;
    }

    // Laid out as bob lays it out (design §6.6): C order, `@[packed]` as pack(1), and each
    // `@[align: n]` (on the record or a field) as an alignment on a member.
    void declareRecord(const RecordInfo* record)
    {
        if (!declared_.insert(record).second) {
            return;
        }
        std::string body;
        for (size_t i = 0; i < record->fields.size(); ++i) {
            const FieldInfo& field = record->fields[i];
            uint64_t align = field.align;
            if (i == 0 && record->align > align) {
                align = record->align;
            }
            body += "    " + (align > 1 ? "BOB_ALIGN(" + std::to_string(align) + ") " : std::string()) + declarator(field.type, cName(field.name)) +
                    (field.bitWidth != 0 ? " : " + std::to_string(field.bitWidth) : std::string()) + ";\n";
        }
        if (record->packed) {
            types_ << "#pragma pack(push, 1)\n";
        }
        types_ << "typedef " << (record->isUnion ? "union " : "struct ") << record->name << " {\n" << body << "} " << record->name << ";\n";
        if (record->packed) {
            types_ << "#pragma pack(pop)\n";
        }
    }

    const ast::Unit* unit_;
    const SemanticModel& model_;
    TargetSystem target_;
    std::ostringstream types_;
    std::set<const void*> declared_;
    std::map<const Type*, std::string> functionNames_;
    int functionCount_ = 0;
};

}

std::string writeCHeader(const ast::Unit* unit, const SemanticModel& model, TargetSystem target)
{
    CHeaderWriter writer(unit, model, target);
    return writer.run();
}

std::vector<std::string> cExports(const SemanticModel& model)
{
    std::vector<std::string> symbols;
    for (const auto& message : model.messages) {
        if (isOwnExport(*message)) {
            symbols.push_back(message->cSymbol);
        }
    }
    return symbols;
}

}
