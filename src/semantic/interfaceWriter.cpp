// Writes a module's interface file (design §11.5): its `interface { }`
// declarations as bob source without bodies, read back by importers with the
// ordinary parser and analyzer. Every name a declaration refers to is
// qualified with its module, so an importer resolves it the same way whatever
// else it imports.

#include "analyzer.h"
#include "layout.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <set>
#include <sstream>

namespace bob::sema {

namespace {

class InterfaceWriter {
public:
    InterfaceWriter(const ast::Unit* unit, const SemanticModel& model, bool forIdentity = false) : unit_(unit), model_(model), forIdentity_(forIdentity) {}

    std::string typeText(const Type* type, bool grouped) const { return spell(type, grouped); }

    std::string body()
    {
        for (const ast::Import* import : unit_->imports) {
            const ModuleInfo* module = model_.moduleNamed(import->name);
            out_ << "import " << import->name;
            if (module != nullptr && !module->version.empty()) {
                out_ << ", " << module->version;
            }
            out_ << ";\n";
        }
        // What the generic blocks' code looks names up through; everything else is written out in full.
        for (const ast::Use* use : model_.exportedGenerics.empty() ? std::vector<ast::Use*>{} : unit_->uses) {
            out_ << "use " << (use->alias.empty() ? "" : use->alias + " := ") << use->path;
            for (size_t i = 0; i < use->names.size(); ++i) {
                out_ << (i == 0 ? " { " : ", ") << use->names[i];
            }
            out_ << (use->selective ? " };\n" : ";\n");
        }
        out_ << "{\n";
        for (const auto& record : model_.records) {
            if (record->origin.exported) {
                inSpace(record->origin, [&]() { writeRecord(*record); });
            }
        }
        for (const auto& info : model_.enums) {
            if (info->origin.exported) {
                inSpace(info->origin, [&]() { writeEnum(*info); });
            }
        }
        for (const auto& named : model_.namedTypes) {
            if (named->origin.exported) {
                inSpace(named->origin, [&]() { writeNamedType(*named); });
            }
        }
        for (const auto& info : model_.classes) {
            if (info->origin.exported) {
                inSpace(info->origin, [&]() { writeClass(*info); });
            }
        }
        for (const ExportedGeneric& generic : model_.exportedGenerics) {
            if (!generic.attributes.empty()) {
                out_ << "    " << generic.attributes << "\n";
            }
            out_ << std::string(generic.column - 1, ' ') << generic.text << "\n";
        }
        for (const auto& constant : model_.constants) {
            if (constant->origin.exported) {
                inSpace(constant->origin, [&]() { writeConstant(*constant); });
            }
        }
        for (const auto& executor : model_.executors) {
            if (executor->origin.exported) {
                inSpace(executor->origin, [&]() { out_ << "    @[executor] " << executor->name << ";\n"; });
            }
        }
        for (const MessageInfo* message : model_.program.messages) {
            if (message->origin.exported) {
                out_ << "    " << signature(*message, true) << ";\n";
            }
        }
        for (const auto& extension : model_.extensions) {
            std::ostringstream added;
            for (const MessageInfo* message : extension->messageList) {
                if (message->origin.exported) {
                    added << "        " << signature(*message, false) << ";\n";
                }
            }
            if (!added.str().empty()) {
                out_ << "    extends " << spell(extension->type, false) << " {\n" << added.str() << "    }\n";
            }
        }
        out_ << "}\n";
        return out_.str();
    }

private:
    std::string moduleOf(const Origin& origin) const { return homeOf(origin) != nullptr ? homeOf(origin)->name : unit_->name; }

    // `geometry.Point`, `io.net.Socket` (design §11.5a).
    std::string qualified(const Origin& origin, const std::string& name) const
    {
        const ModuleInfo* home = homeOf(origin);
        if (forIdentity_) {
            return (home != nullptr ? home->name : std::string()) + "/" + origin.space + "/" + name;
        }
        const std::string inSpace = origin.space.empty() ? name : origin.space + "." + name;
        if (home == nullptr && unit_ == nullptr) {
            // What the unit exports has the name other modules know it by, so a class filled in with it does too.
            const bool isExported = origin.exported || (origin.copy != nullptr && origin.copy->isExported);
            return isExported ? model_.program.name + "." + inSpace : inSpace;
        }
        return moduleOf(origin) + "." + inSpace;
    }

    // A declaration of a namespace goes in a block of its own: blocks may repeat.
    void inSpace(const Origin& origin, const std::function<void()>& write)
    {
        if (origin.space.empty()) {
            write();
            return;
        }
        std::ostringstream inner;
        std::swap(out_, inner);
        write();
        std::swap(out_, inner);
        out_ << "    namespace " << origin.space << " {\n";
        std::istringstream lines(inner.str());
        for (std::string line; std::getline(lines, line);) {
            out_ << "    " << line << "\n";
        }
        out_ << "    }\n";
    }

    std::string spell(const Type* type, bool grouped) const
    {
        type = canonical(type);
        std::string text = spellBare(type);
        const bool isEnclosed = isTuple(type) || type->kind == TypeKind::block || type->kind == TypeKind::cFunction || type->kind == TypeKind::optional;
        const bool needsGroup = text.find(": ") != std::string::npos && !isEnclosed;
        return grouped && needsGroup ? "[" + text + "]" : text;
    }

    const NamedTypeInfo* namedFor(const Type* type) const
    {
        for (const auto& named : model_.namedTypes) {
            if (named->type == type) {
                return named.get();
            }
        }
        return nullptr;
    }

    std::string spellBare(const Type* type) const
    {
        if (const NamedTypeInfo* named = (type->distinctOf != nullptr || isSubrange(type) || type->kind == TypeKind::opaque) ? namedFor(type) : nullptr) {
            return qualified(named->origin, named->name);
        }
        // Built-in types belong to no module: every importer makes its own on first mention.
        switch (type->kind) {
        case TypeKind::record:
            if (type->record->isTuple) {
                std::string out = "tuple [";
                for (const FieldInfo& field : type->record->fields) {
                    out += (field.index == 0 ? "" : ", ") + (type->record->labelled ? field.name + ": " : std::string()) + spell(field.type, false);
                }
                return out + "]";
            }
            if (type->record == model_.interruptFrameRecord.get() || type->record == model_.contractFailureRecord.get() ||
                type->record == model_.traceStepRecord.get()) {
                return type->record->name;
            }
            return qualified(type->record->origin, type->record->name);
        case TypeKind::classType:
            if (type->classInfo == model_.fileClass || type->classInfo == model_.libraryClass || type->classInfo == model_.threadOptionsClass ||
                type->classInfo == model_.nativeThreadClass) {
                return type->classInfo->name;
            }
            if (type->classInfo->blankNumber != 0) {
                return type->name + (forIdentity_ ? "#" + std::to_string(type->classInfo->blankNumber) : "");
            }
            return qualified(type->classInfo->origin, type->classInfo->name);
        case TypeKind::payloadEnum:
            return qualified(type->enumInfo->origin, type->enumInfo->name);
        case TypeKind::enumType:
            if (type->enumInfo == model_.ioErrorEnum || type->enumInfo == model_.fileModeEnum || type->enumInfo == model_.contractPartEnum ||
                type->enumInfo == model_.traceKindEnum || type->enumInfo == model_.threadPriorityEnum || type->enumInfo == model_.comApartmentEnum) {
                return type->enumInfo->name;
            }
            return qualified(type->enumInfo->origin, type->enumInfo->name);
        case TypeKind::optional:
            return spell(type->inner, true) + "?";
        case TypeKind::array:
            return "array of: " + spell(type->inner, true);
        case TypeKind::fixedArray:
            return "array of: " + spell(type->inner, true) + " by: " + spell(type->key, true);
        case TypeKind::dictionary:
            return "dictionary of: " + spell(type->inner, true);
        case TypeKind::hashtable:
            return "hashtable keys: " + spell(type->key, true) + " values: " + spell(type->inner, true);
        case TypeKind::set:
            return "set of: " + spell(type->inner, true);
        case TypeKind::pointer:
            return std::string(type->isVolatile ? "volatilePointer" : "pointer") + " to: " + spell(type->inner, true);
        case TypeKind::slice:
            return "slice of: " + spell(type->inner, true);
        case TypeKind::classObject:
            return type->inner != nullptr ? "Class of: " + spell(type->inner, true) : type->name;
        case TypeKind::ioPort:
            return "port of: " + spell(type->inner, true);
        case TypeKind::subrange:
            if (isEnum(type->inner)) {
                std::string enumName = spell(type->inner, false);
                const EnumInfo* info = type->inner->enumInfo;
                return enumName + " " + info->members[static_cast<size_t>(type->low)].name + " to: " + enumName + " " +
                       info->members[static_cast<size_t>(type->high)].name;
            }
            return std::to_string(type->low) + " to: " + std::to_string(type->high);
        case TypeKind::block:
        case TypeKind::cFunction: {
            std::string text = type->kind == TypeKind::cFunction ? "cFunction {" : type->noalloc ? "@[noalloc] block {" : "block {";
            for (size_t i = 0; i < type->params.size(); ++i) {
                std::string label = i < type->labels.size() ? type->labels[i] + ": " : "";
                text += (i == 0 ? " " : ", ") + label + spell(type->params[i], false);
            }
            if (type->result != nullptr && type->result->kind != TypeKind::voidType) {
                text += " -> " + spell(type->result, false);
            }
            return text + " }";
        }
        case TypeKind::blank:
            return type->name + (forIdentity_ ? "#" + std::to_string(type->count) : "");
        default:
            return type->name;
        }
    }

    static std::string quote(const std::string& text)
    {
        std::string out = "\"";
        for (unsigned char c : text) {
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\t':
                out += "\\t";
                break;
            case '\r':
                out += "\\r";
                break;
            default:
                if (c < 0x20) {
                    char escape[16];
                    std::snprintf(escape, sizeof(escape), "\\u{%X}", c);
                    out += escape;
                }
                else {
                    out += static_cast<char>(c);
                }
            }
        }
        return out + "\"";
    }

    std::string literal(const ConstValue& value, const Type* type) const
    {
        type = canonical(type);
        switch (type->kind) {
        case TypeKind::boolType:
            return value.bits != 0 ? "true" : "false";
        case TypeKind::integer:
        case TypeKind::subrange:
            if (isSubrange(type) && isEnum(type->inner)) {
                return literal(value, type->inner);
            }
            if (type->isSigned) {
                int64_t number = static_cast<int64_t>(value.bits << (64 - type->bits)) >> (64 - type->bits);
                return std::to_string(number);
            }
            return std::to_string(type->bits == 64 ? value.bits : value.bits & ((uint64_t(1) << type->bits) - 1));
        case TypeKind::enumType: {
            const EnumMemberInfo* member = type->enumInfo->memberWithValue(value.bits);
            return spell(type, false) + " " + (member != nullptr ? member->name : "?");
        }
        case TypeKind::character: {
            char text[24];
            std::snprintf(text, sizeof(text), "'\\u{%X}'", static_cast<unsigned>(value.bits));
            return text;
        }
        case TypeKind::real: {
            char text[48];
            std::snprintf(text, sizeof(text), "%.17g", value.real);
            std::string out = text;
            if (out.find_first_of(".en") == std::string::npos) {
                out += ".0";
            }
            return out;
        }
        case TypeKind::string:
            return quote(value.text);
        case TypeKind::record: {
            if (type->record->isTuple) {
                std::string out = "[";
                for (const FieldInfo& field : type->record->fields) {
                    out += (field.index == 0 ? "" : ", ") + (type->record->labelled ? field.name + ": " : std::string()) +
                           literal(value.elements[field.index], field.type);
                }
                return out + "]";
            }
            std::string out = "(" + spell(type, false);
            for (size_t i = 0; i < type->record->fields.size(); ++i) {
                out += " " + type->record->fields[i].name + ": " + literal(value.elements[i], type->record->fields[i].type);
            }
            return out + ")";
        }
        case TypeKind::payloadEnum: {
            const EnumMemberInfo& member = type->enumInfo->members[static_cast<size_t>(value.bits)];
            if (member.payload == nullptr) {
                return spell(type, false) + " " + member.name;
            }
            return "(" + spell(type, false) + " " + member.name + ": " + literal(value.elements[0], member.payload) + ")";
        }
        case TypeKind::optional:
            return value.present ? literal(value.elements[0], type->inner) : "nil";
        case TypeKind::set:
            if (isBitSet(type)) {
                std::string out = "[";
                for (const EnumMemberInfo& member : type->inner->enumInfo->members) {
                    if ((value.bits >> member.value) & 1) {
                        out += (out.size() == 1 ? "" : ", ") + spell(type->inner, false) + " " + member.name;
                    }
                }
                return out + "]";
            }
            [[fallthrough]];
        case TypeKind::array:
        case TypeKind::fixedArray: {
            std::string out = "[";
            for (size_t i = 0; i < value.elements.size(); ++i) {
                out += (i == 0 ? "" : ", ") + literal(value.elements[i], type->inner);
            }
            return out + "]";
        }
        default:
            return "nil";
        }
    }

    // What a class-side message that another module's subclass inherits does with the class it's sent to,
    // with what its `super` sends and contracts do: that module checks it can build the subclass.
    static std::string receiverUses(const MessageInfo& message)
    {
        if (message.isInstance || message.self == nullptr || message.owner->openBelow == nullptr) {
            return "";
        }
        std::set<std::string> uses;
        std::set<const MessageInfo*> seen;
        std::vector<const MessageInfo*> pending{&message};
        while (!pending.empty()) {
            const MessageInfo* each = pending.back();
            pending.pop_back();
            if (each == nullptr || !seen.insert(each).second) {
                continue;
            }
            if (each->selfAsValue) {
                uses.insert("value");
            }
            for (const std::string& selector : each->selfSends) {
                uses.insert("sends " + selector);
            }
            for (const std::vector<const FieldInfo*>& given : each->selfBuilds) {
                std::string build = "builds";
                for (const FieldInfo* field : given) {
                    build += " " + field->name;
                }
                uses.insert(build);
            }
            pending.insert(pending.end(), each->superSends.begin(), each->superSends.end());
            pending.insert(pending.end(), each->inheritedContracts.begin(), each->inheritedContracts.end());
        }
        std::string text;
        for (const std::string& use : uses) {
            text += (text.empty() ? "" : ";") + use;
        }
        return text;
    }

    std::string signature(const MessageInfo& message, bool isProgram) const
    {
        std::vector<std::string> attributes;
        if (message.isOpen && message.owner->isOpen) {
            attributes.push_back("open");
        }
        if (!isProgram && (message.owner != nullptr || message.extension != nullptr) && !message.isInstance) {
            attributes.push_back("static");
        }
        if (message.isOverride) {
            attributes.push_back("override");
        }
        if (message.compileTimeOnly) {
            attributes.push_back("compiletime");
        }
        if (message.isMutating) {
            attributes.push_back("mutating");
        }
        if (message.isAsync) {
            attributes.push_back("async");
        }
        if (message.executor != nullptr && (message.owner == nullptr || message.owner->executor != message.executor)) {
            attributes.push_back("runsOn: " + qualified(message.executor->origin, message.executor->name));
        }
        if (message.isInterrupt) {
            attributes.push_back(message.interruptVector < 0 ? "interrupt" : "interrupt: " + std::to_string(message.interruptVector));
        }
        if (message.isDeferred) {
            attributes.push_back("deferred");
        }
        // Declared, not inferred: the inferred effect would change the fingerprint with every edit.
        if (message.noalloc && !message.isInterrupt) {
            attributes.push_back("noalloc");
        }
        if (message.isProtocolDefault) {
            attributes.push_back("default");
        }
        if (message.isRequired && !message.owner->isProtocol) {
            attributes.push_back("abstract");
        }
        // Kept in the interface for the vtable layout; importers can't send it.
        if (message.isPrivate) {
            attributes.push_back("private");
        }
        // An export is an ordinary message to importers; only an import needs the C ABI.
        if (message.externImport) {
            attributes.push_back("extern: \"C\"");
            attributes.push_back("symbol: " + quote(message.cSymbol));
            if (message.cStringsUtf16) {
                attributes.push_back("strings: utf16");
            }
            if (message.cVariadicFixed >= 0) {
                attributes.push_back("variadic: " + std::to_string(message.cVariadicFixed));
            }
        }
        // What a private subclass's override keeps counts too: importers can't see it.
        std::vector<const MessageInfo*> bodies{&message};
        for (const auto& info : model_.classes) {
            if (message.owner != nullptr && !message.owner->isProtocol && !info->origin.exported && info.get() != message.owner && info->isKindOf(message.owner)) {
                const auto& own = info->sideOf(&message);
                if (auto found = own.find(message.selector); found != own.end() && found->second->params.size() == message.params.size()) {
                    bodies.push_back(found->second);
                }
            }
        }
        std::string keeps;
        if (std::any_of(bodies.begin(), bodies.end(), [](const MessageInfo* body) { return body->selfEscapes; })) {
            keeps = "self";
        }
        for (size_t i = 0; i < message.params.size(); ++i) {
            if (std::any_of(bodies.begin(), bodies.end(), [i](const MessageInfo* body) { return i < body->paramEscapes.size() && body->paramEscapes[i]; })) {
                keeps += (keeps.empty() ? "" : " ") + message.params[i]->name;
            }
        }
        if (!keeps.empty()) {
            attributes.push_back("keeps: \"" + keeps + "\"");
        }
        std::string holds;
        for (size_t i = 0; i < message.params.size(); ++i) {
            if (std::any_of(bodies.begin(), bodies.end(), [i](const MessageInfo* body) { return i < body->paramHeld.size() && body->paramHeld[i]; })) {
                holds += (holds.empty() ? "" : " ") + message.params[i]->name;
            }
        }
        if (!holds.empty()) {
            attributes.push_back("holds: \"" + holds + "\"");
        }
        if (const std::string uses = receiverUses(message); !uses.empty()) {
            attributes.push_back("receiver: " + quote(uses));
        }
        // Failure (design §5.6 item 4): what a send from an importer must handle (overrides
        // below the class count, since importers don't see private subclasses; a class-side
        // message is sent to a class by name, so not for those), and the
        // calling convention when that differs.
        const Type* fails = message.failureType;
        if (message.owner != nullptr && message.isInstance && !message.owner->isProtocol) {
            for (const auto& info : model_.classes) {
                if (info.get() != message.owner && info->isKindOf(message.owner)) {
                    auto own = info->methods.find(message.selector);
                    if (own != info->methods.end()) {
                        joinFailure(fails, own->second->failureType);
                    }
                }
            }
        }
        if (fails != nullptr) {
            attributes.push_back("fails: " + spell(fails, false));
        }
        if (message.slotFailureType != nullptr && (fails == nullptr || canonical(fails) != canonical(message.slotFailureType))) {
            attributes.push_back("abiFails: " + spell(message.slotFailureType, false));
        }
        // The contract's compiled functions, which implementations and overrides elsewhere run.
        if (message.exportedPre || message.exportedPost) {
            std::string parts = message.exportedPre ? "pre" : "";
            if (message.exportedPost) {
                parts += parts.empty() ? "post" : " post";
            }
            if (message.contractFails) {
                parts += " fails";
            }
            attributes.push_back("contract: \"" + parts + "\"");
            if (message.frameSize != 0) {
                attributes.push_back("contractFrame: \"" + std::to_string(message.frameSize) + " " + std::to_string(message.frameAlign) + "\"");
            }
        }
        std::string out;
        if (!attributes.empty()) {
            out += "@[";
            for (size_t i = 0; i < attributes.size(); ++i) {
                out += (i == 0 ? "" : ", ") + attributes[i];
            }
            out += "] ";
        }
        out += "msg ";
        const ast::MessageDecl* decl = message.decl;
        if (decl->messageKind == ast::MessageKind::unary) {
            out += decl->selector;
        }
        else if (decl->messageKind == ast::MessageKind::binary) {
            out += decl->selector + " (" + message.params[0]->name + ": " + spell(message.params[0]->type, false) + ")";
        }
        else if (decl->messageKind == ast::MessageKind::setter) {
            out += decl->selector.substr(0, decl->selector.size() - 2) + " := (" + message.params[0]->name + ": " +
                   spell(message.params[0]->type, false) + ")";
        }
        else {
            for (size_t i = 0; i < decl->params.size(); ++i) {
                auto param = static_cast<const ast::MessageParam*>(decl->params[i]);
                std::string binding = param->name == param->label ? "" : param->name + ": ";
                out += (i == 0 ? "" : " ") + param->label + ": (" + binding + spell(message.params[i]->type, false) + ")";
            }
        }
        if (message.returnType != nullptr && message.returnType->kind != TypeKind::voidType) {
            out += " -> " + (isSelfType(message.returnType) ? typeName(message.returnType) : spell(message.returnType, false));
        }
        return out;
    }

    void writeRecord(const RecordInfo& record)
    {
        std::vector<std::string> attributes;
        if (record.isUnion) {
            attributes.push_back("union");
        }
        if (record.packed) {
            attributes.push_back("packed");
        }
        if (record.align != 0) {
            attributes.push_back("align: " + std::to_string(record.align));
        }
        std::string group;
        for (const std::string& attribute : attributes) {
            group += (group.empty() ? "@[" : ", ") + attribute;
        }
        out_ << "    " << (group.empty() ? "" : group + "] ") << "record " << record.name << " {";
        for (const FieldInfo& field : record.fields) {
            out_ << " " << (field.align != 0 ? "@[align: " + std::to_string(field.align) + "] " : "")
                 << (field.bitWidth != 0 ? "@[bits: " + std::to_string(field.bitWidth) + "] " : "") << field.name << ": " << spell(field.type, false)
                 << ";";
        }
        out_ << " }\n";
    }

    void writeEnum(const EnumInfo& info)
    {
        out_ << "    enum " << info.name << " : " << info.storage->name << " {";
        if (info.hasPayloads) {
            for (const EnumMemberInfo& member : info.members) {
                out_ << " " << member.name << (member.payload != nullptr ? ": " + spell(member.payload, false) : "") << ";";
            }
            out_ << " }\n";
            return;
        }
        for (const EnumMemberInfo& member : info.members) {
            ConstValue value;
            value.bits = member.value;
            out_ << " " << member.name << " := " << literal(value, info.storage) << ";";
        }
        out_ << " }\n";
    }

    void writeNamedType(const NamedTypeInfo& named)
    {
        const Type* type = named.type;
        if (type == nullptr || (!named.isAlias && !isSubrange(type) && type->kind != TypeKind::opaque && type->distinctOf == nullptr)) {
            return;   // of an unknown type, which is reported
        }
        if (named.isAlias) {
            out_ << "    @[alias] type " << named.name << " := " << spell(type, false) << ";\n";
        }
        else if (isSubrange(type) && !isEnum(type->inner)) {
            out_ << "    type " << named.name << " : " << type->inner->name << " := " << type->low << " to: " << type->high << ";\n";
        }
        else if (isSubrange(type)) {
            const EnumInfo* info = type->inner->enumInfo;
            std::string enumName = spell(type->inner, false);
            out_ << "    type " << named.name << " := " << enumName << " " << info->members[static_cast<size_t>(type->low)].name << " to: " << enumName
                 << " " << info->members[static_cast<size_t>(type->high)].name << ";\n";
        }
        else if (type->kind == TypeKind::opaque) {
            out_ << "    type " << named.name << " := opaque" << (type->inner != nullptr ? " inherits " + spell(type->inner, false) : std::string()) << ";\n";
        }
        else {
            out_ << "    type " << named.name << " := " << spell(type->distinctOf, false) << ";\n";
        }
    }

    void writeClass(const ClassInfo& info)
    {
        const std::string runsOn = info.executor != nullptr ? ", runsOn: " + qualified(info.executor->origin, info.executor->name) : "";
        std::string shareable = info.extensionsInside ? ", shareable, extensionsInside" : info.isShareable ? ", shareable" : "";
        std::string unbuildable;
        for (const auto& [selector, fields] : info.unbuildable) {
            unbuildable += (unbuildable.empty() ? ", unbuildable: \"" : ";") + selector + (fields.empty() ? "" : " " + fields);
        }
        if (!unbuildable.empty()) {
            unbuildable += "\"";
        }
        if (info.hidden.any) {
            const auto selectors = [](const std::set<std::string>& names) {
                std::string all;
                for (const std::string& name : names) {
                    all += (all.empty() ? "" : " ") + name;
                }
                return all;
            };
            unbuildable += ", subclassed: \"" + selectors(info.hidden.messages) + ";" + selectors(info.hidden.classMessages) + "\"";
        }
        std::string refused;
        for (const auto& [selector, refusal] : info.hidden.refused) {
            refused += (refused.empty() ? ", unsendable: \"" : ";") + selector + " " + refusal.className + (refusal.missing.empty() ? "" : " " + refusal.missing);
        }
        unbuildable += refused.empty() ? "" : refused + "\"";
        out_ << "    "
             << (info.isProtocol ? "@[protocol] " : (info.isOpen ? "@[open, reflect: " : "@[reflect: ") + std::string(reflectLevelName(info.reflectLevel)) + runsOn + shareable + unbuildable + "] ")
             << "class " << info.name;
        if (info.superclass != nullptr) {
            out_ << " inherits " << spell(info.superclass->type, false);
        }
        if (info.isProtocol) {
            for (const ClassInfo* refined : info.protocols) {
                out_ << " inherits " << spell(refined->type, false);
            }
        }
        else if (!info.protocols.empty()) {
            out_ << " implements ";
            for (size_t i = 0; i < info.protocols.size(); ++i) {
                out_ << (i == 0 ? "" : ", ") << spell(info.protocols[i]->type, false);
            }
        }
        out_ << " {\n";
        // Own fields in index order (the layout), grouped by visibility.
        int group = -1;
        for (const FieldInfo& field : info.fields) {
            if (field.owner != &info || field.isHidden) {
                continue;
            }
            int visibility = field.onlyReadable ? 2 : field.isPublic ? 1 : 0;
            if (visibility != group) {
                if (group != -1) {
                    out_ << " }\n";
                }
                out_ << "        " << (field.onlyReadable ? "readable" : field.isPublic ? "public" : "private") << " {";
                group = visibility;
            }
            const char* ownership = field.ownership == Ownership::weak ? "@[weak] " : field.ownership == Ownership::unowned ? "@[unowned] " : "";
            const char* lock = field.isAtomic ? "@[atomic] " : field.isMutex ? "@[mutex] " : field.isSpinLock ? "@[spinLock] " : "";
            out_ << " " << ownership << lock << (field.initializer != nullptr ? "@[initialized] " : "") << field.name << ": " << spell(field.type, false)
                 << ";";
        }
        if (group != -1) {
            out_ << " }\n";
        }
        for (const MessageInfo* message : info.methodList) {
            if (message->owner == &info && !message->isGenerated()) {
                out_ << "        " << signature(*message, false) << ";\n";
            }
        }
        for (const auto& message : model_.messages) {
            if (message->owner == &info && !message->isInstance && message->decl != nullptr) {
                out_ << "        " << signature(*message, false) << ";\n";
            }
        }
        if (info.initMessage != nullptr) {
            out_ << "        " << signature(*info.initMessage, false) << ";\n";
        }
        if (info.destroyMessage != nullptr) {
            out_ << "        " << signature(*info.destroyMessage, false) << ";\n";
        }
        out_ << "    }\n";
    }

    void writeConstant(const ConstantInfo& constant)
    {
        if (constant.item == nullptr || constant.item->value == nullptr) {
            writeUnevaluated(constant);
            return;
        }
        // A bare-literal constant stays one, so importers' uses adapt to context too.
        if (constant.untyped) {
            out_ << "    @[constant] " << constant.name << " := " << literal(*constant.item->value, constant.type) << ";\n";
            return;
        }
        out_ << "    @[constant] " << constant.name << ": " << spell(constant.type, false) << " := " << literal(*constant.item->value, constant.type)
             << ";\n";
    }

    // Tools analyze without running compile-time code, so what a constant is worth isn't known; its type is.
    void writeUnevaluated(const ConstantInfo& constant)
    {
        if (constant.type == nullptr || constant.type->kind == TypeKind::error) {
            return;
        }
        if (!constant.untyped) {
            out_ << "    @[constant, initialized] " << constant.name << ": " << spell(constant.type, false) << ";\n";
            return;
        }
        const ast::Node* value = constant.value;
        auto unary = ast::nodeCast<ast::UnarySend>(value);   // `5 negated`
        if (unary != nullptr) {
            value = unary->receiver;
        }
        auto integer = ast::nodeCast<ast::IntegerLiteral>(value);
        auto real = ast::nodeCast<ast::RealLiteral>(value);
        std::string text = integer != nullptr ? integer->text : real != nullptr ? real->text : std::string();
        if (unary != nullptr) {
            text = text.rfind('-', 0) == 0 ? text.substr(1) : "-" + text;
        }
        out_ << "    @[constant] " << constant.name << " := " << text << ";\n";
    }

    const ast::Unit* unit_;
    const SemanticModel& model_;
    bool forIdentity_ = false;
    std::ostringstream out_;
};

}

std::string qualifiedTypeName(const Type* type, const SemanticModel& model, bool grouped)
{
    return InterfaceWriter(nullptr, model).typeText(type, grouped);
}

std::string typeIdentity(const Type* type, const SemanticModel& model)
{
    return InterfaceWriter(nullptr, model, true).typeText(type, true);
}

std::string writeInterface(const ast::Unit* unit, const SemanticModel& model, std::string& fingerprint, const std::string& sourcePath)
{
    InterfaceWriter writer(unit, model);
    std::string body = writer.body();
    fingerprint = fingerprintOf(body);
    std::string depends;
    for (const auto& module : model.modules) {
        depends += (depends.empty() ? "" : ";") + module->name + "=" + module->fingerprint;
    }
    std::string escaped = "\"";
    for (char c : sourcePath) {
        escaped += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
    }
    escaped += "\"";
    std::string header = "# The interface of " + std::string(unit->unitKind == ast::UnitKind::library ? "lib" : "module") + " '" + unit->name +
                         "', written by bobc. Don't edit it: recompile " + unit->name + " instead.\n";
    std::string lines;
    for (const ExportedGeneric& generic : model.exportedGenerics) {
        lines += (lines.empty() ? "" : " ") + std::to_string(generic.line);
    }
    std::string links;
    for (const std::string& name : model.links) {
        links += (links.empty() ? "" : " ") + name;
    }
    std::string runs;
    for (const std::string& name : model.modulesRun) {
        runs += (runs.empty() ? "" : " ") + name;
    }
    // What the DLL's layout symbols say, for the next version to compare with (breakingChanges).
    std::string layouts;
    for (const auto& info : model.classes) {
        if (!model.dllName.empty() && info->origin.exported) {
            layouts += (layouts.empty() ? "" : ";") + info->unitName + "." + info->name + "=" + fieldLayout(info.get()) + " " + messageLayout(info.get());
        }
    }
    header += "@[interface: \"" + fingerprint + "\"" + (depends.empty() ? "" : ", depends: \"" + depends + "\"") +
              (model.buildStamp.empty() ? "" : ", built: \"" + model.buildStamp + "\"") + (sourcePath.empty() ? "" : ", source: " + escaped) +
              (lines.empty() ? "" : ", lines: \"" + lines + "\"") +
              (model.needsReflector ? ", reflector: \"needed\"" : "") + (links.empty() ? "" : ", links: \"" + links + "\"") +
              (runs.empty() ? "" : ", runs: \"" + runs + "\"") +
              (model.dllName.empty() ? "" : ", dll: \"" + model.dllName + "\"") +
              (layouts.empty() ? "" : ", layouts: \"" + layouts + "\"") + "] " +
              (unit->unitKind == ast::UnitKind::library ? "lib " : "module ") + unit->name + ", " +
              (unit->version.empty() ? "0.0.0" : unit->version) + "\n";
    return header + body;
}

}
