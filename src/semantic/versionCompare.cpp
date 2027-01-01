#include "versionCompare.h"

#include <algorithm>
#include <map>
#include <set>

namespace bob::sema {

namespace {

using namespace ast;

// One thing a caller can rely on. `text` says it after the item's name: "answers 'bool'".
struct Fact {
    std::string aspect;
    std::string written;    // of a type: as written, each name as what it means; empty when it's inferred
    std::string resolved;   // of a type: what it stands for; else what is compared
    std::string text;
};

struct Item {
    std::string name;
    SourceRange range;
    std::vector<Fact> facts;
    std::map<std::string, Item> members;   // by what tells them apart
    std::vector<std::string> order;        // of a record's fields: its constructor gives them in order
    const MessageInfo* message = nullptr;
    const ClassInfo* classInfo = nullptr;
    const SemanticModel* model = nullptr;   // the class's
};

std::string quoted(const std::string& text)
{
    return "'" + text + "'";
}

std::string listed(const std::set<std::string>& names)
{
    std::string text;
    for (const std::string& name : names) {
        text += (text.empty() ? "" : ", ") + quoted(name);
    }
    return text;
}

const Unit* unitOf(const Node* node)
{
    while (node != nullptr && node->parent != nullptr) {
        node = node->parent;
    }
    return nodeCast<Unit>(node);
}

std::string nameOf(const Node* decl)
{
    for (const Property& property : propertiesOf(decl)) {
        if (std::string_view(property.name) == "name") {
            return property.value;
        }
    }
    auto assignment = nodeCast<Assignment>(decl);
    auto statement = nodeCast<ExpressionStmt>(decl);
    auto target = nodeCast<Identifier>(assignment != nullptr ? assignment->target : statement != nullptr ? statement->expression : nullptr);
    return target != nullptr ? target->name : std::string();
}

// What a module offers.
class Surface {
public:
    explicit Surface(const ModuleVersion& version) : version_(version)
    {
        root_.name = version.unit->name;
        root_.range = version.unit->nameRange;
        const std::string number = version.unit->version.empty() ? "0.0.0" : version.unit->version;
        say(root_, "version", number, "is version " + number);
        addDeclarations(*version.model, false);
        if (version.model->blockModel != nullptr) {
            addDeclarations(*version.model->blockModel, true);
            addGenericExtensions(*version.model->blockModel);
        }
    }

    const Item& root() const { return root_; }

    Item describe(const MessageInfo& message, const SemanticModel& model, const std::string& owner) const
    {
        const MessageDecl* decl = message.decl;
        Item item;
        item.name = (owner.empty() ? "" : owner + " ") + message.selector;
        item.range = decl->selectorRange;
        item.message = &message;
        for (size_t i = 0; i < decl->params.size() && i < message.params.size(); ++i) {
            auto param = static_cast<const MessageParam*>(decl->params[i]);
            const std::string place = param->label.empty() ? "" : " for '" + param->label + ":'";
            sayType(item, "param" + std::to_string(i), param->type, message.params[i]->type, model, "takes ", place);
        }
        if (decl->returnType != nullptr) {
            sayType(item, "result", decl->returnType, message.returnType, model, "answers ", "");
        }
        else {
            say(item, "result", "", "answers nothing");
        }
        const Type* fails = failureOutside(model, message);
        say(item, "fails", fails != nullptr ? qualifiedTypeName(fails, model, false) : "",
            fails != nullptr ? "can fail with a " + quoted(typeName(fails)) : "can't fail");
        const ClassInfo* in = message.owner;
        const std::string runsOn = message.executor != nullptr && (in == nullptr || in->executor != message.executor) ? message.executor->name : "";
        say(item, "runsOn", runsOn, runsOn.empty() ? "isn't '@[runsOn:]'" : "runs on " + quoted(runsOn));
        sayAttribute(item, "noalloc", message.noalloc);
        sayAttribute(item, "async", message.isAsync);
        sayAttribute(item, "open", message.isOpen && in != nullptr && in->isOpen);
        sayAttribute(item, "compiletime", message.compileTimeOnly);
        sayAttribute(item, "mutating", message.isMutating);
        sayAttribute(item, "deferred", message.isDeferred);
        sayAttribute(item, "interrupt", message.isInterrupt);
        sayEither(item, "private", message.isPrivate, "is private", "isn't private");
        sayEither(item, "required", message.isRequired, "has no body, so what implements it must have one", "has a body");
        const std::string c = !message.externImport ? "" : message.cVariadicFixed >= 0 ? "variadic " + std::to_string(message.cVariadicFixed) : "import";
        say(item, "import", c, c.empty() ? "is bob's own, which needs no 'unsafe'" : c == "import" ? "is a C function, which needs 'unsafe'" : "is a variadic C function");
        return item;
    }

private:
    static void say(Item& item, const std::string& aspect, const std::string& value, const std::string& text) { item.facts.push_back({aspect, "", value, text}); }

    static void sayEither(Item& item, const std::string& aspect, bool is, const std::string& yes, const std::string& no)
    {
        say(item, aspect, is ? "yes" : "", is ? yes : no);
    }

    static void sayAttribute(Item& item, const std::string& name, bool has) { sayEither(item, name, has, "is '@[" + name + "]'", "isn't '@[" + name + "]'"); }

    void sayType(Item& item, const std::string& aspect, const Node* node, const Type* type, const SemanticModel& model, const std::string& before,
                 const std::string& after) const
    {
        const std::string resolved = type != nullptr ? qualifiedTypeName(type, model, false) : "";
        const std::string shown = node != nullptr ? source(node->range) : type != nullptr ? typeName(type) : "?";
        item.facts.push_back({aspect, node != nullptr ? meaning(node, model) : "", resolved, before + "a " + quoted(shown) + after});
    }

    // The text of `range`, with one space for each gap.
    std::string source(SourceRange range) const
    {
        std::string text;
        for (char c : version_.text.substr(range.begin, range.end - range.begin)) {
            const bool isSpace = c == ' ' || c == '\t' || c == '\r' || c == '\n';
            if (!isSpace || (!text.empty() && text.back() != ' ')) {
                text += isSpace ? ' ' : c;
            }
        }
        return text;
    }

    // `geometry.shapes.Point`; a blank is its place among the block's.
    static std::string declared(const Node* decl)
    {
        if (auto blank = nodeCast<GenericParam>(decl)) {
            const std::vector<Node*>& blanks = static_cast<const GenericDecl*>(blank->parent)->params;
            return "blank " + std::to_string(std::find(blanks.begin(), blanks.end(), blank) - blanks.begin());
        }
        std::string name = nameOf(decl);
        for (const Node* above = decl->parent; above != nullptr; above = above->parent) {
            if (auto space = nodeCast<NamespaceDecl>(above)) {
                name = space->name + "." + name;
            }
        }
        const Unit* unit = unitOf(decl);
        return (unit != nullptr ? unit->name + "." : "") + name;
    }

    // A type as written, but the same however its names are spelled (`Point`, `geometry.Point`).
    static std::string meaning(const Node* node, const SemanticModel& model)
    {
        if (node == nullptr) {
            return "";
        }
        if (auto known = model.nameDeclarations.find(node->id); known != model.nameDeclarations.end() && known->second != nullptr) {
            return declared(known->second);
        }
        if (auto name = nodeCast<TypeName>(node)) {
            return name->name;
        }
        std::string text = std::string("(") + nodeKindName(node->kind);
        for (const Property& property : propertiesOf(node)) {
            text += std::string(" ") + property.name + "=" + property.value;
        }
        for (const ChildRef& child : childrenOf(node)) {
            text += std::string(" ") + child.role + ":" + meaning(child.node, model);
        }
        return text + ")";
    }

    Item& add(const Origin& origin, const std::string& name, SourceRange range, const std::string& kind)
    {
        const std::string full = origin.space.empty() ? name : origin.space + "." + name;
        Item& item = root_.members[full];
        item.name = full;
        item.range = range;
        say(item, "kind", kind, "is " + kind);
        return item;
    }

    // `isGeneric`: only what stands in generic blocks, filled in with the blocks' own blanks.
    static bool isOffered(const Origin& origin, bool isGeneric)
    {
        return isGeneric ? origin.copy != nullptr && origin.copy->isOwn && origin.copy->isExported : origin.module == nullptr && origin.exported && origin.copy == nullptr;
    }

    static const std::string& nameIn(const Origin& origin, const std::string& name) { return origin.copy != nullptr ? origin.copy->patternName : name; }

    void addDeclarations(const SemanticModel& model, bool isGeneric)
    {
        for (const auto& record : model.records) {
            if (record->decl != nullptr && isOffered(record->origin, isGeneric)) {
                addRecord(*record, model);
            }
        }
        for (const auto& info : model.enums) {
            if (info->decl != nullptr && isOffered(info->origin, isGeneric)) {
                addEnum(*info, model);
            }
        }
        for (const auto& info : model.classes) {
            if (info->decl != nullptr && isOffered(info->origin, isGeneric)) {
                addClass(*info, model);
            }
        }
        if (isGeneric) {
            return;
        }
        for (const auto& named : model.namedTypes) {
            if (named->decl != nullptr && isOffered(named->origin, false)) {
                addNamedType(*named, model);
            }
        }
        for (const auto& constant : model.constants) {
            if (isOffered(constant->origin, false)) {
                Item& item = add(constant->origin, constant->name, constant->nameRange, "a constant");
                sayType(item, "type", constant->typeNode, constant->type, model, "is ", "");
            }
        }
        for (const auto& executor : model.executors) {
            if (isOffered(executor->origin, false)) {
                add(executor->origin, executor->name, executor->nameRange, "an executor");
            }
        }
        for (const MessageInfo* message : model.program.messages) {
            if (message->decl != nullptr && isOffered(message->origin, false)) {
                root_.members.emplace("msg " + message->selector, describe(*message, model, version_.unit->name));
            }
        }
        for (const auto& extension : model.extensions) {
            for (const MessageInfo* message : extension->messageList) {
                auto block = message->decl != nullptr ? nodeCast<ExtendsDecl>(message->decl->parent) : nullptr;
                if (block != nullptr && isOffered(message->origin, false)) {
                    addExtension(*block, *message, model);
                }
            }
        }
    }

    void addExtension(const ExtendsDecl& block, const MessageInfo& message, const SemanticModel& model)
    {
        const std::string type = source(block.target->range);
        root_.members.emplace(std::string("extends ") + (message.isInstance ? "" : "static ") + meaning(block.target, model) + " " + message.selector,
                              describe(message, model, type));
    }

    void addGenericExtensions(const SemanticModel& model)
    {
        for (const auto& copy : model.genericCopies) {
            auto block = nodeCast<ExtendsDecl>(copy->tree);
            if (!copy->isOwn || !copy->isExported || copy->added == nullptr || block == nullptr) {
                continue;
            }
            for (const MessageInfo* message : copy->added->messageList) {
                if (message->decl != nullptr && message->decl->parent == block) {
                    addExtension(*block, *message, model);
                }
            }
        }
    }

    // What a generic declaration's blanks can be filled in with.
    void sayBlanks(Item& item, const Origin& origin, const SemanticModel& model) const
    {
        if (origin.copy == nullptr) {
            say(item, "blanks", "", "isn't generic");
            return;
        }
        std::string blanks;
        std::string shown;
        for (const Node* node : origin.copy->block->params) {
            auto param = static_cast<const GenericParam*>(node);
            blanks += "[" + (param->valueType == nullptr ? "type" : meaning(param->valueType, model)) + "]";
            shown += (shown.empty() ? "" : ", ") + source(param->range);
        }
        say(item, "blanks", blanks, "is generic in '[" + shown + "]'");
        std::set<std::string> requirements;
        std::set<std::string> written;
        for (const RequiresDecl* each : origin.copy->requirements) {
            requirements.insert(meaning(each, model));
            written.insert(source(each->range));
        }
        std::string all;
        for (const std::string& each : requirements) {
            all += each + ";";
        }
        say(item, "requires", all, written.empty() ? "requires nothing of its blanks" : "has " + listed(written));
    }

    void addRecord(const RecordInfo& record, const SemanticModel& model)
    {
        Item& item = add(record.origin, nameIn(record.origin, record.name), record.decl->nameRange, "a record");
        sayBlanks(item, record.origin, model);
        sayEither(item, "union", record.isUnion, "is a '@[union]', whose fields need 'unsafe'", "isn't a '@[union]'");
        for (const FieldInfo& field : record.fields) {
            Item& member = item.members[field.name];
            member.name = item.name + " " + field.name;
            member.range = field.decl != nullptr ? field.decl->nameRange : item.range;
            sayType(member, "type", field.decl != nullptr ? field.decl->type : nullptr, field.type, model, "is ", "");
            item.order.push_back(field.name);
        }
    }

    void addEnum(const EnumInfo& info, const SemanticModel& model)
    {
        Item& item = add(info.origin, nameIn(info.origin, info.name), info.decl->nameRange, "an enum");
        sayBlanks(item, info.origin, model);
        if (!info.hasPayloads) {
            sayType(item, "storage", info.decl->storageType, info.storage, model, "is stored as ", "");
        }
        for (const Node* node : info.decl->members) {
            auto decl = static_cast<const EnumMember*>(node);
            const EnumMemberInfo* each = info.member(decl->name);
            Item& member = item.members[decl->name];
            member.name = item.name + " " + decl->name;
            member.range = decl->nameRange;
            if (decl->payloadType != nullptr && each != nullptr) {
                sayType(member, "payload", decl->payloadType, each->payload, model, "carries ", "");
            }
            else {
                say(member, "payload", "", "carries nothing");
            }
        }
    }

    void addNamedType(const NamedTypeInfo& named, const SemanticModel& model)
    {
        const char* kind = named.isAlias                               ? "another name for a type"
                           : named.type->kind == TypeKind::opaque      ? "an opaque handle"
                           : isSubrange(named.type)                    ? "a range"
                                                                       : "a type of its own";
        Item& item = add(named.origin, named.name, named.decl->nameRange, kind);
        sayAttribute(item, "noalloc", named.noalloc);
        if (named.type->kind == TypeKind::opaque) {
            const std::string base = named.decl->base != nullptr ? source(named.decl->base->range) : "";
            say(item, "base", named.decl->base != nullptr ? meaning(named.decl->base, model) : "", base.empty() ? "inherits nothing" : "inherits " + quoted(base));
        }
    }

    void addClass(const ClassInfo& info, const SemanticModel& model)
    {
        Item& item = add(info.origin, nameIn(info.origin, info.name), info.decl->nameRange, info.isProtocol ? "a protocol" : "a class");
        item.classInfo = &info;
        item.model = &model;
        sayBlanks(item, info.origin, model);
        // The class it inherits may be filled in, so by its written name.
        if (info.superclass != nullptr) {
            sayType(item, "superclass", info.decl->superclass, info.superclass->type, model, "inherits ", "");
        }
        else {
            say(item, "superclass", "", "inherits nothing");
        }
        std::set<std::string> protocols;
        std::set<std::string> full;
        for (const ClassInfo* protocol : info.isProtocol ? std::vector<const ClassInfo*>(info.protocols.begin(), info.protocols.end()) : info.conformedProtocols()) {
            protocols.insert(protocol->name);
            full.insert(protocol->unitName + "." + protocol->name);
        }
        say(item, "protocols", listed(full), protocols.empty() ? "implements no protocol" : "implements " + listed(protocols));
        sayAttribute(item, "open", info.isOpen);
        sayAttribute(item, "shareable", info.isShareable);
        sayAttribute(item, "extensionsInside", info.extensionsInside);
        sayEither(item, "synchronized", info.isSynchronized, "can be shared, by its '@[atomic]' and '@[mutex]' fields", "has fields that aren't '@[atomic]' or '@[mutex]'");
        say(item, "runsOn", info.executor != nullptr ? info.executor->name : "",
            info.executor != nullptr ? "runs on " + quoted(info.executor->name) : "isn't '@[runsOn:]'");
        if (!info.isProtocol) {
            const std::string level = reflectLevelName(info.reflectLevel);
            say(item, "reflect", level, "has the reflection level " + quoted(level));
            sayEither(item, "abstract", info.isAbstract(), "is abstract", "isn't abstract");
            sayEither(item, "destroy", info.destroyingClass() != nullptr, "has a 'destroy', so it can't be copied", "has no 'destroy'");
            sayEither(item, "defaultable", info.defaultable, "can be made without giving a field", "can't be made without giving a field");
            sayEither(item, "hidden", info.openBelow == nullptr && info.hidden.any, "has a private subclass, which a 'case' over its subclasses needs an 'else' for",
                      "has no private subclass");
        }
        for (const FieldInfo& field : info.fields) {
            if (field.owner == &info && field.isPublic && !field.isHidden && field.decl != nullptr) {
                addField(item, field, model);
            }
        }
        for (const auto& message : model.messages) {
            // A subclass in another module can send a private one to itself.
            const bool isUsable = !message->isPrivate || info.openBelow != nullptr;
            const bool isSent = !message->isInit && !message->isDestroy && !message->isGenerated();
            if (message->owner == &info && message->decl != nullptr && isSent && isUsable) {
                item.members.emplace((message->isInstance ? "msg " : "static ") + message->selector, describe(*message, model, item.name));
            }
        }
    }

    void addField(Item& item, const FieldInfo& field, const SemanticModel& model) const
    {
        Item& member = item.members[field.name];
        member.name = item.name + " " + field.name;
        member.range = field.decl->nameRange;
        sayType(member, "type", field.decl->type, field.type, model, "is ", "");
        sayEither(member, "readable", field.onlyReadable, "can only be read", "can be changed");
        sayEither(member, "required", field.required, "has to be given a value when the object is made", "can be left out when the object is made");
        const char* held = field.ownership == Ownership::weak ? "weak" : field.ownership == Ownership::unowned ? "unowned" : "";
        say(member, "held", held, *held == '\0' ? "is neither '@[weak]' nor '@[unowned]'" : "is '@[" + std::string(held) + "]'");
        const char* lock = field.isAtomic ? "atomic" : field.isMutex ? "mutex" : field.isSpinLock ? "spinLock" : "";
        say(member, "lock", lock, *lock == '\0' ? "has no lock" : "is '@[" + std::string(lock) + "]'");
    }

    const ModuleVersion& version_;
    Item root_;
};

class Comparison {
public:
    Comparison(const ModuleVersion& first, const ModuleVersion& other) : first_(first), other_(other), firstSurface_(first), otherSurface_(other) {}

    std::vector<VersionDifference> run()
    {
        compare(firstSurface_.root(), otherSurface_.root());
        std::stable_sort(found_.begin(), found_.end(), [](const VersionDifference& a, const VersionDifference& b) {
            return a.isInFirst != b.isInFirst ? a.isInFirst : a.range.begin < b.range.begin;
        });
        return std::move(found_);
    }

private:
    void compare(const Item& first, const Item& other)
    {
        for (const Fact& fact : first.facts) {
            const auto same = std::find_if(other.facts.begin(), other.facts.end(), [&](const Fact& each) { return each.aspect == fact.aspect; });
            if (same == other.facts.end()) {
                continue;
            }
            const bool areWritten = !fact.written.empty() && !same->written.empty();
            if (areWritten ? fact.written == same->written : fact.resolved == same->resolved) {
                continue;
            }
            found_.push_back({false, other.range,
                              quoted(other.name) + " " + same->text + " for " + other_.systems + ", but " + fact.text + " for " + first_.systems + " (" + first_.path + ")"});
            if (fact.aspect == "kind") {
                return;   // nothing else of it compares
            }
        }
        bool hasSameMembers = first.members.size() == other.members.size();
        for (const auto& [key, member] : first.members) {
            const auto same = other.members.find(key);
            if (same != other.members.end()) {
                compare(member, same->second);
                continue;
            }
            hasSameMembers = false;
            missing(member, other, true);
        }
        for (const auto& [key, member] : other.members) {
            if (first.members.count(key) == 0) {
                missing(member, first, false);
            }
        }
        if (hasSameMembers && first.order != other.order) {
            found_.push_back({false, other.range,
                              quoted(other.name) + " has its fields in another order for " + other_.systems + " than for " + first_.systems + " (" + first_.path +
                                  "), and they're given in order"});
        }
    }

    // `member`, of the first version or the other, isn't declared by `in`, its owner in the one it's compared with.
    void missing(const Item& member, const Item& in, bool isFirsts)
    {
        // A message can be the superclass's there.
        if (member.message != nullptr && in.classInfo != nullptr) {
            const MessageInfo* message = member.message;
            const MessageInfo* inherited = message->isInstance ? in.classInfo->lookup(message->selector) : in.classInfo->lookupClassSide(message->selector);
            if (inherited != nullptr && !inherited->isGenerated() && inherited->decl != nullptr) {
                if (inherited->origin.module == nullptr) {
                    compareInherited(member, *inherited, in, isFirsts);
                }
                return;
            }
        }
        const ModuleVersion& has = isFirsts ? first_ : other_;
        const ModuleVersion& lacks = isFirsts ? other_ : first_;
        found_.push_back({isFirsts, member.range, quoted(member.name) + " is only there for " + has.systems + ", not for " + lacks.systems + " (" + lacks.path + ")"});
    }

    void compareInherited(const Item& member, const MessageInfo& inherited, const Item& in, bool isFirsts)
    {
        const Surface& surface = isFirsts ? otherSurface_ : firstSurface_;
        Item found = surface.describe(inherited, *in.model, in.name);
        // Those two are the superclass's to report.
        std::erase_if(found.facts, [](const Fact& fact) { return fact.aspect == "open" || fact.aspect == "required"; });
        if (isFirsts) {
            compare(member, found);
        }
        else {
            compare(found, member);
        }
    }

    const ModuleVersion& first_;
    const ModuleVersion& other_;
    Surface firstSurface_;
    Surface otherSurface_;
    std::vector<VersionDifference> found_;
};

}

std::vector<VersionDifference> versionDifferences(const ModuleVersion& first, const ModuleVersion& other)
{
    return Comparison(first, other).run();
}

}
