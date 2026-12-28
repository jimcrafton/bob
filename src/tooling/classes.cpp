#include "sourceText.h"
#include "workspaceImpl.h"

#include <algorithm>
#include <unordered_map>

// The `classes` request (docs/serve.md): the syntax tree gives the order, text and ranges, the semantic model what
// each type and message is.
namespace bob::tooling {

namespace {

using namespace bob::ast;

class ClassLister {
public:
    explicit ClassLister(const query::Session& session) : session_(session), model_(&session.model()), text_(session.file().text())
    {
        for (const sema::SemanticModel* model : {model_, static_cast<const sema::SemanticModel*>(model_->blockModel.get())}) {
            for (size_t i = 0; model != nullptr && i < model->classes.size(); ++i) {
                if (model->classes[i]->decl != nullptr) {
                    classes_[model->classes[i]->decl] = model->classes[i].get();
                }
            }
        }
    }

    std::vector<TypeItem> list()
    {
        if (session_.unit() == nullptr) {
            return {};
        }
        addTypes(session_.unit()->items, "");
        for (const ExtendsDecl* extends : extensions_) {
            addExtension(extends);
        }
        // The generic blocks' own names mean what they do there.
        for (const Node* extends : genericExtensions_) {
            const AnalyzedCode code = codeAt(session_, extends->range.begin);
            if (auto copy = nodeCast<ExtendsDecl>(code.root)) {
                model_ = code.model;
                addExtension(copy);
            }
        }
        return std::move(items_);
    }

private:
    void addTypes(const std::vector<Node*>& nodes, const std::string& space)
    {
        for (const Node* node : nodes) {
            if (auto section = nodeCast<UnitSection>(node)) {
                addTypes(section->items, space);
            }
            else if (auto inner = nodeCast<NamespaceDecl>(node)) {
                addTypes(inner->items, space.empty() ? inner->name : space + "." + inner->name);
            }
            else if (auto extends = nodeCast<ExtendsDecl>(node)) {
                extensions_.push_back(extends);
            }
            else if (auto cls = nodeCast<ClassDecl>(node)) {
                addClass(cls, cls->name, space);
            }
            else if (auto block = nodeCast<GenericDecl>(node)) {
                addGeneric(block, space);
            }
            else {
                addValueType(node, std::string(typeNameOf(node)), space);
            }
        }
    }

    void addValueType(const Node* node, const std::string& written, const std::string& space)
    {
        if (auto record = nodeCast<RecordDecl>(node)) {
            TypeItem& item = add(record, "record", written, record->nameRange, space);
            if (record->base != nullptr) {
                item.base = typeUse(record->base);
            }
            for (const Node* field : record->fields) {
                addField(item, field, "public");
            }
        }
        else if (auto enumeration = nodeCast<EnumDecl>(node)) {
            add(enumeration, "enum", written, enumeration->nameRange, space);
        }
    }

    TypeItem& add(const Node* decl, const char* kind, const std::string& name, SourceRange nameRange, const std::string& space)
    {
        itemOf_[decl] = items_.size();
        TypeItem& item = items_.emplace_back();
        item.kind = kind;
        item.name = name;
        item.module = session_.unit()->name;
        item.space = space;
        item.range = rangeIn(session_.file(), decl->range);
        item.nameRange = rangeIn(session_.file(), nameRange);
        return item;
    }

    // Its types, each as the copy that is filled in with the block's own blanks; one with errors as it's written.
    void addGeneric(const GenericDecl* block, const std::string& space)
    {
        for (const Node* node : block->items) {
            if (node->kind == NodeKind::extendsDecl) {
                genericExtensions_.push_back(node);
            }
            const std::string written(typeNameOf(node));
            if (written.empty()) {
                continue;
            }
            const AnalyzedCode code = codeAt(session_, node->range.begin);
            const Node* const copy = code.root != nullptr && code.root->kind == node->kind ? code.root : nullptr;
            const sema::SemanticModel* const unit = model_;
            model_ = copy != nullptr ? code.model : unit;
            if (auto cls = nodeCast<ClassDecl>(copy != nullptr ? copy : node)) {
                addClass(cls, written, space);
            }
            else {
                addValueType(copy != nullptr ? copy : node, written, space);
            }
            for (const Node* param : block->params) {
                items_.back().blanks.push_back(textOf(text_, param));
            }
            model_ = unit;
        }
    }

    void addClass(const ClassDecl* decl, const std::string& written, const std::string& space)
    {
        const bool isProtocol = hasAttribute(decl, "protocol");
        TypeItem& item = add(decl, isProtocol ? "protocol" : "class", written, decl->nameRange, space);
        if (decl->superclass != nullptr) {
            item.base = typeUse(decl->superclass);
        }
        for (const Node* protocol : decl->protocols) {
            item.protocols.push_back(typeUse(protocol));
        }
        auto found = classes_.find(decl);
        const sema::ClassInfo* info = found != classes_.end() ? found->second : nullptr;
        item.isOpen = info != nullptr && info->isOpen;
        for (const Node* member : decl->members) {
            if (auto message = nodeCast<MessageDecl>(member)) {
                addMessage(item, message, info, "public");
            }
            auto group = nodeCast<FieldGroup>(member);
            if (group == nullptr) {
                continue;
            }
            const char* access = visibilityName(group->visibility);
            for (const Node* node : group->fields) {
                if (auto message = nodeCast<MessageDecl>(node)) {
                    addMessage(item, message, info, access);
                }
                else {
                    addField(item, node, access);
                }
            }
        }
    }

    // `extends T { … }` of a type declared here: its messages and protocols are the type's own.
    void addExtension(const ExtendsDecl* decl)
    {
        const sema::Type* type = resolved(decl->target);
        if (type == nullptr) {
            return;
        }
        const Node* target = type->classInfo != nullptr  ? static_cast<const Node*>(type->classInfo->decl)
                             : type->record != nullptr   ? static_cast<const Node*>(type->record->decl)
                             : type->enumInfo != nullptr ? static_cast<const Node*>(type->enumInfo->decl)
                                                         : nullptr;
        auto found = itemOf_.find(target);
        if (found == itemOf_.end()) {
            return;
        }
        TypeItem& item = items_[found->second];
        for (const Node* protocol : decl->protocols) {
            item.protocols.push_back(typeUse(protocol));
        }
        for (const Node* member : decl->members) {
            if (auto message = nodeCast<MessageDecl>(member)) {
                addMessage(item, message, type->classInfo, "public");
                item.messages.back().isExtension = true;
            }
        }
    }

    void addField(TypeItem& item, const Node* node, const char* access)
    {
        auto field = nodeCast<FieldDecl>(node);
        if (field == nullptr) {
            return;
        }
        FieldItem& result = item.fields.emplace_back();
        result.name = field->name;
        result.access = access;
        result.range = rangeIn(session_.file(), field->range);
        result.nameRange = rangeIn(session_.file(), field->nameRange);
        result.type = declaredType(field, field->type);
    }

    void addMessage(TypeItem& item, const MessageDecl* decl, const sema::ClassInfo* owner, const char* access)
    {
        MessageItem& result = item.messages.emplace_back();
        result.selector = decl->selector;
        result.access = access;
        result.classSide = hasAttribute(decl, "static") || hasAttribute(decl, "extern");
        result.range = rangeIn(session_.file(), decl->range);
        result.nameRange = rangeIn(session_.file(), decl->selectorRange);
        for (const Node* node : decl->params) {
            auto param = nodeCast<MessageParam>(node);
            if (param == nullptr) {
                continue;
            }
            ParameterItem& parameter = result.parameters.emplace_back();
            parameter.keyword = param->label.empty() ? "" : param->label + ":";
            parameter.name = param->name;
            parameter.range = rangeIn(session_.file(), param->range);
            parameter.nameRange = rangeIn(session_.file(), param->nameRange);
            parameter.type = declaredType(param, param->type);
        }
        if (decl->returnType != nullptr) {
            result.returnType = typeUse(decl->returnType);
        }
        result.isAbstract = !result.classSide && (decl->body == nullptr || isContractOnly(decl)) && decl->selector != "init" && decl->selector != "destroy";
        if (owner != nullptr) {
            const auto& own = result.classSide ? owner->classMethods : owner->methods;
            auto declared = own.find(decl->selector);
            result.isOpen = declared != own.end() && declared->second->isOpen;
        }
        const bool sendable = decl->selector != "init" && decl->selector != "destroy";
        if (owner != nullptr && !result.classSide && sendable) {
            relate(result, owner);
        }
        else if (owner != nullptr && result.classSide) {
            auto own = owner->classMethods.find(decl->selector);
            result.overrides = own != owner->classMethods.end() && own->second->overridden != nullptr;
        }
    }

    // What the message replaces: a superclass's message or a protocol's default; and whether a protocol asks for it.
    void relate(MessageItem& message, const sema::ClassInfo* owner) const
    {
        if (owner->superclass != nullptr) {
            const sema::MessageInfo* inherited = owner->superclass->lookup(message.selector);
            message.overrides = inherited != nullptr && !inherited->isCopy && !inherited->isRequired;
            message.implements = inherited != nullptr && inherited->isRequired;
        }
        for (const sema::ClassInfo* protocol : owner->conformedProtocols()) {
            auto found = protocol->methods.find(message.selector);
            if (found == protocol->methods.end()) {
                continue;
            }
            message.implements = true;
            message.overrides = message.overrides || owner->isProtocol || found->second->isProtocolDefault;
        }
    }

    // What the analyzer resolved a written type to; null when it couldn't, or never got to it.
    const sema::Type* resolved(const Node* node) const
    {
        auto found = node != nullptr ? model_->typeNodes.find(node->id) : model_->typeNodes.end();
        const sema::Type* type = found != model_->typeNodes.end() ? sema::canonical(found->second) : nullptr;
        return type != nullptr && type->kind != sema::TypeKind::error ? type : nullptr;
    }

    TypeUse declaredType(const Node* declaration, const Node* type) const
    {
        TypeUse result = typeUse(type);
        for (const Attribute* attribute : declaration->attributes) {
            result.attributes.push_back(textOf(text_, attribute));
        }
        return result;
    }

    static std::shared_ptr<const TypeUse> share(TypeUse type) { return std::make_shared<const TypeUse>(std::move(type)); }

    // A type as written: its shape from the syntax, so a part that doesn't resolve leaves the rest readable.
    TypeUse typeUse(const Node* node) const
    {
        TypeUse result;
        if (node == nullptr) {
            return result;
        }
        const sema::Type* type = resolved(node);
        if (auto optional = nodeCast<OptionalType>(node)) {
            result = typeUse(optional->inner);
            result.optional = true;
        }
        else if (auto message = nodeCast<TypeMessage>(node)) {
            containerUse(result, message);
        }
        else if (type != nullptr) {
            result = typeOf(type);
        }
        else if (auto name = nodeCast<TypeName>(node)) {
            result.name = name->name;
        }
        result.resolved = type != nullptr;
        result.text = textOf(text_, node);
        result.range = rangeIn(session_.file(), node->range);
        return result;
    }

    void containerUse(TypeUse& result, const TypeMessage* message) const
    {
        auto receiver = nodeCast<TypeName>(message->receiver);
        const std::string name = receiver != nullptr ? receiver->name : "";
        const std::string& selector = message->selector;
        const std::vector<Node*>& arguments = message->arguments;
        if (name == "hashtable" && selector == "keys:values:") {
            result.container = "hashtable";
            result.key = share(typeUse(arguments[0]));
            result.value = share(typeUse(arguments[1]));
        }
        else if (name == "array" && selector == "of:by:") {
            result.container = "fixedArray";
            result.value = share(typeUse(arguments[0]));
            result.key = share(typeUse(arguments[1]));
        }
        else if (name == "Task" && (selector == "of:" || selector == "of:fails:" || selector == "fails:")) {
            result.container = "task";
            if (selector != "fails:") {
                result.value = share(typeUse(arguments[0]));
            }
        }
        else if ((name == "pointer" || name == "volatilePointer") && selector == "to:") {
            result.container = "pointer";
            result.value = share(typeUse(arguments[0]));
        }
        else if (selector == "of:" && (name == "array" || name == "dictionary" || name == "set" || name == "slice" || name == "port")) {
            result.container = name;
            result.value = share(typeUse(arguments[0]));
        }
        else if (selector == "of:" && name == "Class") {
            result.container = "class";
            result.value = share(typeUse(arguments[0]));
        }
        else if (const sema::Type* type = resolved(message)) {
            result = typeOf(type);
        }
    }

    // A resolved type with nothing written for its parts: a name, or what an alias stands for.
    TypeUse typeOf(const sema::Type* type) const
    {
        using sema::TypeKind;
        TypeUse result;
        type = sema::canonical(type);
        if (type == nullptr || type->kind == TypeKind::error) {
            return result;
        }
        if (type->kind == TypeKind::optional) {
            result = typeOf(type->inner);
            result.optional = true;
            result.text = sema::typeName(type);
            return result;
        }
        result.resolved = true;
        result.text = sema::typeName(type);
        // The plain `Class` holds nothing in particular.
        const char* container = type->kind == TypeKind::classObject && type->inner == nullptr ? nullptr : containerName(type->kind);
        if (container != nullptr) {
            result.container = container;
            if (type->inner != nullptr && type->inner->kind != TypeKind::voidType) {
                result.value = share(typeOf(type->inner));
            }
            if (type->key != nullptr && type->kind != TypeKind::task && type->kind != TypeKind::classObject) {
                result.key = share(typeOf(type->key));
            }
            return result;
        }
        result.name = result.text;
        if (type->classInfo != nullptr) {
            name(result, type->classInfo->isProtocol ? "protocol" : "class", writtenName(type->classInfo->origin, type->classInfo->decl, type->classInfo->name),
                 type->classInfo->origin, type->classInfo->decl != nullptr);
        }
        else if (type->record != nullptr) {
            name(result, type->record->isTuple ? "tuple" : "record", type->record->isTuple ? result.text : writtenName(type->record->origin, type->record->decl, type->record->name), type->record->origin,
                 type->record->decl != nullptr);
        }
        else if (type->enumInfo != nullptr && (type->kind == TypeKind::enumType || type->kind == TypeKind::payloadEnum)) {
            name(result, "enum", writtenName(type->enumInfo->origin, type->enumInfo->decl, type->enumInfo->name), type->enumInfo->origin, type->enumInfo->decl != nullptr);
        }
        else if (type->kind == TypeKind::block || type->kind == TypeKind::blockToInfer || type->kind == TypeKind::cFunction) {
            result.kind = "block";
        }
        else if (type->kind == TypeKind::blank) {
            result.kind = "blank";
        }
        else {
            result.kind = type->kind == TypeKind::subrange ? "range" : "builtin";
            for (const auto& named : model_->namedTypes) {
                if (named->type == type && !named->isAlias) {
                    name(result, "type", named->name, named->origin, true);
                    break;
                }
            }
        }
        return result;
    }

    // `Stack`, of one that's filled in.
    static std::string writtenName(const sema::Origin& origin, const Node* decl, const std::string& name)
    {
        const Node* written = writtenType(origin, decl);
        return written != decl ? std::string(typeNameOf(written)) : name;
    }

    void name(TypeUse& result, const char* kind, const std::string& name, const sema::Origin& origin, bool declared) const
    {
        result.kind = kind;
        result.name = name;
        if (declared) {
            result.module = sema::homeOf(origin) != nullptr ? sema::homeOf(origin)->name : session_.unit()->name;
            result.space = origin.space;
        }
    }

    static const char* containerName(sema::TypeKind kind)
    {
        using sema::TypeKind;
        switch (kind) {
        case TypeKind::array:
            return "array";
        case TypeKind::fixedArray:
            return "fixedArray";
        case TypeKind::dictionary:
            return "dictionary";
        case TypeKind::hashtable:
            return "hashtable";
        case TypeKind::set:
            return "set";
        case TypeKind::pointer:
            return "pointer";
        case TypeKind::slice:
            return "slice";
        case TypeKind::ioPort:
            return "port";
        case TypeKind::task:
            return "task";
        case TypeKind::classObject:
            return "class";
        default:
            return nullptr;
        }
    }

    const query::Session& session_;
    const sema::SemanticModel* model_;   // the unit's, or for the code of its generic blocks, theirs
    std::string_view text_;
    std::unordered_map<const Node*, const sema::ClassInfo*> classes_;
    std::unordered_map<const Node*, size_t> itemOf_;
    std::vector<const ExtendsDecl*> extensions_;
    std::vector<const Node*> genericExtensions_;
    std::vector<TypeItem> items_;
};

}

std::vector<TypeItem> Workspace::classes(const std::string& path)
{
    return ClassLister(impl_->analyzed(impl_->document(path))).list();
}

}
