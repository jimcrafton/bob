// Generic blocks (docs/bob-proposal-generics.md): `Vector of: int32` becomes a class of its own, made
// from a copy of the generic one's syntax tree, and so do records and enums. Its nodes have their own
// ids, so nothing after name lookup knows it was ever generic.

#include "analyzerInternal.h"
#include "ast/astClone.h"
#include "layout.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

const char* overflowName(OverflowMode mode)
{
    return mode == OverflowMode::wrap ? "wrap" : mode == OverflowMode::saturate ? "saturate" : "trap";
}

// The line a block's parameters are on: in an interface file, attributes may come before them.
uint32_t blockLine(const SourceFile& file, const GenericDecl* decl)
{
    return file.lineColumn(decl->params.empty() ? decl->range.begin : decl->params.front()->range.begin).line;
}

}

void Analyzer::declareGeneric(const GenericDecl* decl)
{
    for (const Attribute* attribute : decl->attributes) {
        if (!importing()) {
            misplacedAttribute(attribute, "the attribute '@[" + attribute->name + "]' on a generic block");
        }
    }
    // `generic [T: type]`, without the block.
    const SourceRange header{decl->range.begin, decl->params.empty() ? decl->range.end : decl->params.back()->range.end + 1};
    std::vector<GenericItem*> items;
    for (const Node* item : decl->items) {
        if (auto extends = nodeCast<ExtendsDecl>(item)) {
            declareGenericExtension(decl, extends);
            items.push_back(genericExtensions_.back().get());
            continue;
        }
        auto classDecl = nodeCast<ClassDecl>(item);
        auto record = nodeCast<RecordDecl>(item);
        auto enumDecl = nodeCast<EnumDecl>(item);
        if (classDecl == nullptr && record == nullptr && enumDecl == nullptr) {
            continue;
        }
        const std::string& name = classDecl != nullptr ? classDecl->name : record != nullptr ? record->name : enumDecl->name;
        if (declaredHere(name)) {
            error(classDecl != nullptr ? classDecl->nameRange : record != nullptr ? record->nameRange : enumDecl->nameRange, "sema.redeclared", "'" + name + "' is already declared");
            continue;
        }
        generics_.push_back(std::make_unique<GenericType>());
        GenericType& generic = *generics_.back();
        generic.block = decl;
        generic.decl = item;
        generic.name = name;
        generic.origin = currentOrigin();
        generic.settings = unitSettings();
        items.push_back(&generic);
    }
    if (importing()) {
        // Its module checked it.
        importedBlocks_[unitModule_].insert(decl);
        for (GenericItem* generic : items) {
            readImportedGeneric(decl, *generic);
        }
        return;
    }
    if (!space_.empty()) {
        error(header, "sema.invalidNamespace", "a generic block belongs at unit level or in a module's section, not in a namespace");
        return;
    }
    if (exporting_) {
        exportGeneric(decl);
    }
    for (GenericItem* generic : items) {
        generic->isBuilt = true;   // until fillInGenerics has checked the block
    }
}

std::vector<Analyzer::GenericItem*> Analyzer::genericItems() const
{
    std::vector<GenericItem*> items;
    for (const auto& generic : generics_) {
        items.push_back(generic.get());
    }
    for (const auto& extension : genericExtensions_) {
        items.push_back(extension.get());
    }
    return items;
}

GenericSettings Analyzer::unitSettings() const
{
    GenericSettings result{unitOverflow_, unitReflect_, unitNoalloc_, true};
    const_cast<Analyzer*>(this)->contractsSetting(unit_, result.contracts);
    return result;
}

void Analyzer::exportGeneric(const GenericDecl* decl)
{
    if (options_.source == nullptr) {
        return;
    }
    const GenericSettings settings = unitSettings();
    ExportedGeneric exported;
    auto say = [&](const std::string& text) { exported.attributes += (exported.attributes.empty() ? "@[" : ", ") + text; };
    if (settings.overflow != OverflowMode::trap) {
        say(std::string("overflow: ") + overflowName(settings.overflow));
    }
    if (settings.reflect != ReflectLevel::introspect) {
        say(std::string("reflect: ") + reflectLevelName(settings.reflect));
    }
    if (settings.noalloc) {
        say("noalloc");
    }
    if (!settings.contracts) {
        say("contracts: off");
    }
    exported.attributes += exported.attributes.empty() ? "" : "]";
    for (char c : options_.source->text().substr(decl->range.begin, decl->range.end - decl->range.begin)) {
        if (c != '\r') {
            exported.text += c;   // the same interface whatever the file's line ends are
        }
    }
    exported.column = options_.source->lineColumn(decl->range.begin).column;
    exported.line = blockLine(*options_.source, decl);
    model_.exportedGenerics.push_back(std::move(exported));
}

void Analyzer::readImportedGeneric(const GenericDecl* decl, GenericItem& generic)
{
    generic.isBuilt = true;
    generic.settings = GenericSettings{};
    generic.settings.overflow = overflowFrom(decl, OverflowMode::trap, {"overflow", "reflect", "noalloc", "contracts"});
    contractsSetting(decl, generic.settings.contracts);
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "reflect") {
            reflectAttribute(attribute, generic.settings.reflect);
        }
        generic.settings.noalloc = generic.settings.noalloc || attribute->name == "noalloc";
    }
    const std::vector<uint32_t>& lines = unitModule_->genericLines;
    const size_t earlier = importedBlocks_[unitModule_].size() - 1;
    if (earlier < lines.size()) {
        generic.lineShift = static_cast<int64_t>(lines[earlier]) - blockLine(*unitModule_->file, decl);
    }
}

bool isTypeWord(const std::string& name)
{
    static const std::unordered_set<std::string> words{"array", "dictionary", "hashtable", "set", "slice", "port", "Task", "Class"};
    return words.count(name) != 0;
}

void Analyzer::reportBareGeneric(const Node* name, const GenericType& found)
{
    if (!found.isBuilt) {
        return;
    }
    const std::string& generic = found.name;
    std::string blanks;
    for (const Node* node : found.block->params) {
        blanks += (blanks.empty() ? "" : ", ") + static_cast<const GenericParam*>(node)->name;
    }
    auto send = nodeCast<KeywordSend>(name->parent);
    if (send != nullptr && send->receiver == name && send->selector.rfind("of:", 0) == 0) {
        if (send->parenthesized) {
            error(send->arguments.front(), "sema.genericArguments", "this can't fill in " + blanks + " of '" + generic + "'; write it as where a type is declared, as in '(" + generic + " of: int32)'");
            return;
        }
        error(send->range, "sema.genericArguments",
              "in an expression, a type such as '" + generic + " of: …' goes in parentheses: '(" + generic + " of: …)'", parenthesize(send));
        return;
    }
    if (name->kind == NodeKind::identifier && found.decl->kind != NodeKind::classDecl) {
        error(name, "sema.genericArguments", "'" + generic + "' is generic, so say what fills in " + blanks + ": '(" + generic + " of: …)'");
        return;
    }
    error(name, "sema.genericArguments", "'" + generic + "' is generic, so say what fills in " + blanks + ": '" + generic + " of: …'");
}

void Analyzer::fillInGenerics(const std::vector<UnitItem>& items)
{
    // Now that every type of the unit is declared.
    for (const UnitItem& item : items) {
        auto block = nodeCast<GenericDecl>(item.node);
        if (block == nullptr || importing() || !item.space.empty() || (checkBlankNames(block) && checkRequires(block))) {
            continue;
        }
        for (GenericItem* generic : genericItems()) {
            generic->isBuilt = generic->isBuilt && generic->block != block;
        }
    }
    if (generics_.empty() && genericExtensions_.size() == coreExtensions_) {
        return;
    }
    const bool exporting = exporting_;
    exporting_ = false;
    resolveValueParams(items);
    for (const auto& extension : genericExtensions_) {
        extension->inTarget.clear();
        findFilledBlanks(extension->decl->target, *extension, extension->inTarget);
        extension->isBuilt = extension->isBuilt && (extension->origin.module != nullptr || checkExtensionTarget(*extension));
    }
    if (!importing() && isBlockCheck_) {
        copyBlocks(items);
    }
    else if (!importing()) {
        checkBlocks();
    }
    for (const UnitItem& item : items) {
        if (item.node->kind != NodeKind::genericDecl) {
            LookupScope scope(*this, Origin{unitModule_, false, item.space});
            fillInUses(item.node);
        }
    }
    fillInCopies();
    if (!importing()) {
        shareCopies();
    }
    exporting_ = exporting;
}

void Analyzer::fillInCopies()
{
    // A copy's own uses may make more copies.
    for (; filledCopies_ < model_.genericCopies.size(); ++filledCopies_) {
        const GenericCopy* copy = model_.genericCopies[filledCopies_].get();
        if (copy->extension != nullptr && !copy->isOwn) {
            continue;   // copyExtension does it
        }
        LookupScope scope(*this, Origin{nullptr, false, "", copy});
        fillInUses(copy->tree);
        for (const RequiresDecl* requirement : copy->requirements) {
            fillInUses(requirement);
        }
    }
}

// ---------------------------------------------------------------------------
// Classes shared with other modules

const GenericCopy* Analyzer::filledInPart(const Type* type, bool isAny)
{
    std::unordered_set<const Type*> seen;
    std::vector<const Type*> pending{type};
    while (!pending.empty()) {
        const Type* next = canonical(pending.back());
        pending.pop_back();
        if (next == nullptr || !seen.insert(next).second) {
            continue;
        }
        const GenericCopy* copy = copyOf(next);
        if (copy != nullptr && (isAny || copy->classInfo != nullptr)) {
            return copy;
        }
        pending.insert(pending.end(), next->params.begin(), next->params.end());
        pending.insert(pending.end(), {next->inner, next->key, next->result});
        if (isTuple(next)) {
            for (const FieldInfo& field : next->record->fields) {
                pending.push_back(field.type);
            }
        }
        // One the unit declares itself answers for what it holds.
        if (copy != nullptr && copy->enumInfo != nullptr) {
            for (const EnumMemberInfo& member : copy->enumInfo->members) {
                pending.push_back(member.payload);
            }
        }
    }
    return nullptr;
}

void Analyzer::findPrivateExtensions()
{
    for (const PendingExtension& pending : pendingExtensions_) {
        if (pending.module != nullptr || pending.exporting || pending.copy != nullptr) {
            continue;
        }
        LookupScope scope(*this, Origin{nullptr, false, pending.space});
        diagnostics_.mute(true);   // declareExtensions reports what's wrong with it
        const Type* type = canonical(resolveType(pending.decl->target));
        diagnostics_.mute(false);
        diagnostics_.forgetMuted();
        muteOutsideBlocks();
        for (const Node* member : pending.decl->members) {
            if (auto message = nodeCast<MessageDecl>(member); message != nullptr && type != types_.error()) {
                privateExtensions_.insert({typeIdentity(type, model_), message->selector});
            }
        }
    }
}

std::string Analyzer::privatelyMet(const GenericCopy* copy)
{
    for (const Node* item : copy->block->items) {
        auto requirement = nodeCast<RequiresDecl>(item);
        if (requirement == nullptr) {
            continue;
        }
        for (size_t i = 0; i < copy->arguments.size(); ++i) {
            if (static_cast<const GenericParam*>(copy->block->params[i])->name != requirement->param || copy->arguments[i].isValue) {
                continue;
            }
            const std::string type = typeIdentity(copy->arguments[i].type, model_);
            for (const Node* message : requirement->messages) {
                const std::string& selector = static_cast<const MessageDecl*>(message)->selector;
                const auto generic = extensionsBySelector_.find(selector);
                const bool isGeneric = generic != extensionsBySelector_.end() &&
                                       std::any_of(generic->second.begin(), generic->second.end(), [&](const GenericExtension* each) {
                                           std::vector<GenericArgument> ignored;
                                           return each->origin.module == nullptr && !each->origin.exported &&
                                                  extendedType(*each, copy->arguments[i].type, ignored) != nullptr;
                                       });
                if (isGeneric || privateExtensions_.count({type, selector}) != 0) {
                    return "'" + typeName(copy->arguments[i].type) + " " + selector + "'";
                }
            }
        }
    }
    return "";
}

// A type or message only this unit knows makes a class of its own, whose symbols no other unit's can be.
void Analyzer::shareCopies()
{
    findPrivateExtensions();
    for (const auto& copy : model_.genericCopies) {
        shareCopy(copy.get());
    }
}

void Analyzer::shareCopy(const GenericCopy* copy)
{
    if (copy->pattern == nullptr) {
        return;   // the messages of an `extends` are the unit's own, as any extension's are
    }
    const bool isKnown = std::all_of(copy->arguments.begin(), copy->arguments.end(), [&](const GenericArgument& each) { return isInterfaceType(each.type); });
    const bool isShared = copy->isExported && isKnown && privatelyMet(copy).empty();
    model_.genericCopies[copy->number - 1]->isShared = isShared;
    ClassInfo* info = copy->classInfo;
    if (info == nullptr) {
        return;
    }
    info->isShared = isShared;
    if (copy->home != nullptr) {
        info->unitName = info->isShared ? copy->home->name : model_.program.name + "." + copy->home->name;
    }
}

void Analyzer::checkPrivateUse(SourceRange range, const Declaration& declared)
{
    const Node* node = declarationNode(declared);
    // Only a declaration the unit wrote: not a blank, a class made from a block, or one the compiler made.
    if (node != nullptr && node->id < SemanticModel::kFirstModuleId && declared.origin->module == nullptr && !declared.origin->exported &&
        node->kind != NodeKind::genericParam && (declared.named == nullptr || declared.named->decl != nullptr)) {
        reportPrivateUse(range, qualifiedSpelling(declared));
    }
}

void Analyzer::checkPrivateUse(SourceRange range, const MessageInfo* target)
{
    // A class's messages are in the interface if it is.
    const bool isExported = target->origin.exported || (target->origin.copy != nullptr && target->origin.copy->isExported);
    if (target->owner == nullptr && target->decl != nullptr && !target->imported && !isExported) {
        reportPrivateUse(range, target->extension != nullptr ? typeName(target->extension->type) + " " + target->selector : target->selector);
    }
}

void Analyzer::reportPrivateUse(SourceRange range, const std::string& name)
{
    if (!isBlockCheck_ || lookupCopy_ == nullptr || !lookupCopy_->isOwn || !lookupCopy_->isExported) {
        return;
    }
    const std::string compiled = lookupCopy_->pattern != nullptr ? "'" + lookupCopy_->patternName + "'" : "this extension";
    error(range, "sema.privateInInterface",
          "'" + name + "' isn't in the interface section, and other modules compile " + compiled + " from this code, so they'd need it; move '" + name + "' there, or this generic block to 'implementation'");
}

// Sends are compiled knowing every subclass, and another module may make one this unit never sees.
void Analyzer::refuseInherited(const ClassInfo* info, const ClassInfo* parent)
{
    const GenericCopy* copy = info->origin.copy;
    if (copy != nullptr && copy->isExported && copy->home == nullptr) {
        unsupported(info->decl->superclass, "inheriting a class in a generic block of a module's interface", "a later step of generics");
    }
    else if (parent->origin.copy != nullptr && parent->origin.copy->isExported && parent->origin.copy->home == nullptr) {
        unsupported(info->decl->superclass, "inheriting '" + parent->name + "', whose generic block is in the module's interface,", "a later step of generics");
    }
}

bool Analyzer::isTypeMessage(const Node* node)
{
    auto send = nodeCast<KeywordSend>(node);
    if (send == nullptr || send->type == nullptr) {
        return false;
    }
    if (!send->arguments.empty()) {
        const std::string& name = static_cast<const TypeName*>(static_cast<const TypeMessage*>(send->type)->receiver)->name;
        const bool isType = (isTypeWord(name) || genericNamed(name) != nullptr) && lookupLocal(name) == nullptr && selfField(name) == nullptr;
        if (send->isType != isType) {
            send->isType = isType;
        }
    }
    return send->isType;
}

const Type* Analyzer::checkTypeMessage(const KeywordSend* send)
{
    const std::string& name = static_cast<const TypeName*>(static_cast<const TypeMessage*>(send->type)->receiver)->name;
    if (!isTypeWord(name) && genericNamed(name) == nullptr) {
        // Only the parser took it for a type.
        if (check(send->receiver, nullptr) != types_.error()) {
            error(send, "sema.expectedType", "'" + name + "' isn't a generic type, so it can't be given one here");
        }
        return types_.error();
    }
    const Type* named = resolveType(send->type);
    return named == types_.error() ? named : types_.metaOf(named);
}

bool Analyzer::isBareGenericSend(const KeywordSend* send)
{
    const std::string name = dottedName(send->receiver);
    return !name.empty() && send->selector.rfind("of:", 0) == 0 && genericNamed(name) != nullptr && lookupLocal(name) == nullptr && selfField(name) == nullptr;
}

bool Analyzer::namesType(const Node* node)
{
    const std::string name = dottedName(node);
    return name.empty() ? isTypeMessage(node) : isTypeName(name);
}

bool Analyzer::isFieldName(const Node* node, const std::string& name)
{
    const auto declares = [&](const std::vector<Node*>& members) {
        return std::any_of(members.begin(), members.end(), [&](const Node* member) {
            auto group = nodeCast<FieldGroup>(member);
            const std::vector<Node*> fields = group != nullptr ? group->fields : std::vector<Node*>{const_cast<Node*>(member)};
            return std::any_of(fields.begin(), fields.end(), [&](const Node* each) {
                auto field = nodeCast<FieldDecl>(each);
                return field != nullptr && field->name == name;
            });
        });
    };
    const Node* type = node->parent;
    while (type != nullptr && type->kind != NodeKind::classDecl && type->kind != NodeKind::extendsDecl) {
        type = type->parent;
    }
    std::unordered_set<const Node*> seen;
    while (type != nullptr && seen.insert(type).second) {
        const Node* next = nullptr;
        if (auto decl = nodeCast<ClassDecl>(type)) {
            if (declares(decl->members)) {
                return true;
            }
            next = decl->superclass;
        }
        else if (auto record = nodeCast<RecordDecl>(type)) {
            if (declares(record->fields)) {
                return true;
            }
            next = record->base;
        }
        else {
            next = static_cast<const ExtendsDecl*>(type)->target;
        }
        if (auto message = nodeCast<TypeMessage>(next)) {
            next = message->receiver;
        }
        auto named = nodeCast<TypeName>(next);
        const Declaration declared = named != nullptr ? lookupName(named->name) : Declaration{};
        type = declared.generic != nullptr ? declared.generic->decl
               : declared.classInfo != nullptr ? static_cast<const Node*>(declared.classInfo->decl)
               : declared.record != nullptr ? static_cast<const Node*>(declared.record->decl) : nullptr;
    }
    return false;
}

std::vector<FixIt> Analyzer::parenthesize(const KeywordSend* send)
{
    // `Found of: int32 nothing` was read as `Found of: (int32 nothing)`.
    const Node* last = send->selector.rfind("keys:values:", 0) == 0 ? send->arguments[1] : send->arguments.front();
    while (last->kind == NodeKind::unarySend && !last->parenthesized) {
        last = static_cast<const UnarySend*>(last)->receiver;
    }
    const std::string name = dottedName(last);
    const bool isList = last->kind == NodeKind::arrayLiteral || last->kind == NodeKind::tupleLiteral;
    if (last->parenthesized || (!isList && name.empty()) || isTypeWord(name) || (!name.empty() && genericNamed(name) != nullptr)) {
        return {};
    }
    const uint32_t begin = send->receiver->range.begin;
    return {FixIt{{begin, begin}, "("}, FixIt{{last->range.end, last->range.end}, ")"}};
}

void Analyzer::fillInUses(const Node* root)
{
    std::vector<const Node*> pending{root};
    while (!pending.empty()) {
        const Node* node = pending.back();
        pending.pop_back();
        auto message = nodeCast<TypeMessage>(node);
        auto receiver = message != nullptr ? nodeCast<TypeName>(message->receiver) : nullptr;
        const bool fillsIn = receiver != nullptr && message->selector == "of:" && genericNamed(receiver->name) != nullptr;
        if (fillsIn) {
            resolveType(message);
        }
        if (auto send = nodeCast<KeywordSend>(node); send != nullptr && send->type != nullptr && !send->arguments.empty()) {
            const std::string& name = static_cast<const TypeName*>(static_cast<const TypeMessage*>(send->type)->receiver)->name;
            send->isType = (isTypeWord(name) || genericNamed(name) != nullptr) && !isFieldName(send, name);
        }
        auto typeName = nodeCast<TypeName>(node);
        auto identifier = nodeCast<Identifier>(node);
        if (typeName != nullptr || identifier != nullptr) {
            if (const GenericType* generic = sameBlock(typeName != nullptr ? typeName->name : identifier->name)) {
                copyType(node, *generic, lookupCopy_->arguments);
            }
        }
        const ChildList children = childrenOf(node);
        for (auto child = children.rbegin(); child != children.rend(); ++child) {
            if (!fillsIn || child->node != receiver) {
                pending.push_back(child->node);
            }
        }
    }
}

const Type* Analyzer::fillInGeneric(const TypeMessage* use)
{
    auto known = genericUses_.find(use->id);
    if (known != genericUses_.end() && model_.nameDeclarations.count(use->receiver->id) != 0) {
        return known->second;
    }
    const GenericType& generic = *genericNamed(static_cast<const TypeName*>(use->receiver)->name, use->receiver->range);
    if (known != genericUses_.end()) {
        model_.nameDeclarations[use->receiver->id] = generic.decl;   // a use that doesn't fit, which checkBlocks reported
        return known->second;
    }
    noteName(use->receiver, Declaration{.generic = &generic, .origin = &generic.origin});
    std::vector<GenericArgument> arguments;
    const Type* type = types_.error();
    if (generic.isBuilt && genericArguments(use, generic, arguments)) {
        if (const GenericCopy* copy = copyType(use, generic, arguments)) {
            if (copy->enumInfo != nullptr) {
                resolveEnum(copy->enumInfo);
            }
            type = copy->type();
            if (isBlockCheck_ && !importing() && (lookupCopy_ == nullptr || lookupCopy_->isOwn)) {
                usesToFit_.push_back({use, copy, lookupCopy_});
            }
        }
    }
    genericUses_[use->id] = type;
    return type;
}

// What `of:` gives each parameter, in the parameters' order: a list in order, or by name. One parameter
// takes what follows, or a list that names it.
bool Analyzer::givenArguments(const TypeMessage* use, const GenericType& generic, std::vector<const Node*>& given)
{
    const std::vector<Node*>& params = generic.block->params;
    auto paramName = [&](size_t i) -> const std::string& { return static_cast<const GenericParam*>(params[i])->name; };
    given.assign(params.size(), nullptr);
    if (params.size() == 1) {
        given[0] = use->arguments[0];
        auto list = nodeCast<TupleType>(given[0]);
        if (list != nullptr && list->isList) {
            auto only = static_cast<const TupleTypeElement*>(list->elements[0]);
            if (list->elements.size() > 1 || only->name != paramName(0)) {
                if (static_cast<const GenericParam*>(params[0])->valueType != nullptr) {
                    error(list, "sema.genericArguments", "'" + generic.name + "' has one blank, the value '" + paramName(0) + "', and this is a list");
                    return false;
                }
                std::string written;
                for (const Node* node : list->elements) {
                    auto element = static_cast<const TupleTypeElement*>(node);
                    const Type* type = resolveType(element->type);
                    if (type == types_.error()) {
                        return false;
                    }
                    written += (written.empty() ? "" : ", ") + (element->name.empty() ? "" : element->name + ": ") + typeName(type);
                }
                const uint32_t begin = list->range.begin;
                error(list->range, "sema.genericArguments", "'" + generic.name + "' has one blank; to fill it with a tuple, write 'tuple [" + written + "]'",
                      {FixIt{{begin, begin}, "tuple "}});
                return false;
            }
            given[0] = only->type;
        }
    }
    else {
        std::string blanks;
        for (size_t i = 0; i < params.size(); ++i) {
            blanks += (i == 0 ? "" : ", ") + paramName(i);
        }
        const std::string takes = "'" + generic.name + "' has " + std::to_string(params.size()) + " blanks to fill in (" + blanks + ")";
        auto list = nodeCast<TupleType>(use->arguments[0]);
        if (list == nullptr || !list->isList || list->elements.size() != params.size()) {
            error(use->arguments[0], "sema.genericArguments",
                  takes + ", and this gives " + std::to_string(list != nullptr && list->isList ? list->elements.size() : 1) + "; write '" + generic.name + " of: [" + blanks + "]'");
            return false;
        }
        const bool named = !static_cast<const TupleTypeElement*>(list->elements[0])->name.empty();
        for (size_t i = 0; i < params.size(); ++i) {
            auto element = static_cast<const TupleTypeElement*>(list->elements[i]);
            if (element->name.empty() == named) {
                error(element, "sema.genericArguments", takes + ": name all of them or none");
                return false;
            }
            size_t at = named ? 0 : i;
            while (named && at < params.size() && paramName(at) != element->name) {
                ++at;
            }
            if (at == params.size() || given[at] != nullptr) {
                error(element, "sema.genericArguments",
                      takes + (at == params.size() ? "; there's no '" + element->name + "'" : "; '" + element->name + "' is filled in twice"));
                return false;
            }
            given[at] = element->type;
        }
    }
    return true;
}

bool Analyzer::genericArguments(const TypeMessage* use, const GenericType& generic, std::vector<GenericArgument>& arguments)
{
    const std::vector<Node*>& params = generic.block->params;
    auto paramName = [&](size_t i) -> const std::string& { return static_cast<const GenericParam*>(params[i])->name; };
    std::vector<const Node*> given;
    if (!givenArguments(use, generic, given)) {
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < params.size(); ++i) {
        GenericArgument& argument = arguments.emplace_back();
        if (auto param = static_cast<const GenericParam*>(params[i]); param->valueType != nullptr) {
            ok = valueArgument(given[i], param, argument) && ok;
            continue;
        }
        const Type* type = resolveType(given[i]);
        if (type != types_.error() && (!isValueType(type) || type->pending || type->kind == TypeKind::blockToInfer || type->kind == TypeKind::reflector)) {
            error(given[i], "sema.genericArguments",
                  "'" + typeName(type) + "' can't fill in '" + paramName(i) + "'" +
                      (type->pending ? "; write it in full, such as 'array of: int32' or 'block { int32 -> bool }'" : ""));
            type = types_.error();
        }
        ok = ok && type != types_.error();
        argument.type = type;
    }
    return ok;
}

void Analyzer::resolveValueParams(const std::vector<UnitItem>& items)
{
    LookupScope scope(*this, Origin{unitModule_});
    for (const UnitItem& item : items) {
        auto block = nodeCast<GenericDecl>(item.node);
        for (const Node* node : block != nullptr ? block->params : std::vector<Node*>{}) {
            auto param = static_cast<const GenericParam*>(node);
            if (param->valueType == nullptr) {
                continue;
            }
            const Type* type = resolveType(param->valueType);
            const Type* plain = canonical(type);
            const bool isPlainEnum = plain->kind == TypeKind::enumType && !plain->enumInfo->hasPayloads;
            if (isInteger(plain) || (isSubrange(plain) && isInteger(plain->inner)) || plain->kind == TypeKind::boolType || isPlainEnum) {
                valueParams_[param] = type;
                continue;
            }
            if (type != types_.error()) {
                error(param->valueType, "sema.invalidGenericValue",
                      "'" + param->name + "' can't be a '" + typeName(type) + "': a generic's value is a whole number, a 'bool' or an enum whose members carry nothing");
            }
            for (GenericItem* generic : genericItems()) {
                generic->isBuilt = generic->isBuilt && generic->block != block;
            }
        }
    }
}

bool Analyzer::valueArgument(const Node* node, const GenericParam* param, GenericArgument& argument)
{
    const Type* type = valueParams_.at(param);
    const Type* plain = canonical(type);
    const std::string takes = "'" + param->name + "' is a value of type '" + typeName(type) + "'";
    const std::string name = constantName(node);
    const bool isType = node->kind == NodeKind::typeName ? lookupName(name, node->range).constant == nullptr
                                                         : node->kind == NodeKind::optionalType || node->kind == NodeKind::tupleType ||
                                                               node->kind == NodeKind::typeMessage || node->kind == NodeKind::blockType;
    if (isType) {
        error(node, "sema.genericArguments", takes + ", and " + (name.empty() ? "this" : "'" + name + "'") + " isn't a constant");
        return false;
    }
    const std::optional<TypeConstant> value = typeConstant(node);
    if (!value) {
        return false;
    }
    const bool isWhole = isInteger(plain) || (isSubrange(plain) && isInteger(plain->inner));
    if (isWhole ? value->type != types_.int64() : value->type != plain) {
        error(node, "sema.genericArguments", takes + ", and this is a " + (value->type == types_.int64() ? "whole number" : "'" + typeName(value->type) + "'"));
        return false;
    }
    const uint64_t magnitude = value->value < 0 ? static_cast<uint64_t>(-(value->value + 1)) + 1 : static_cast<uint64_t>(value->value);
    if (isWhole && value->isKnown && !integerFits(magnitude, value->value < 0, plain)) {
        error(node, "sema.literalOutOfRange", takes + ", and " + std::to_string(value->value) + " doesn't fit in it");
        return false;
    }
    argument.type = type;
    argument.isValue = true;
    argument.value = value->value;
    argument.isKnown = value->isKnown;
    argument.text = !value->isKnown                       ? constantText(node)
                    : isWhole                             ? std::to_string(value->value)
                    : plain->kind == TypeKind::boolType   ? (value->value != 0 ? "true" : "false")
                                                          : qualifiedTypeName(type, model_, false) + " " + plain->enumInfo->members[static_cast<size_t>(value->value)].name;
    return true;
}

// What a parameter means in the copy's code. A value is a constant like any other, one that needs no code run.
void Analyzer::addBlank(GenericCopy* copy, const GenericParam* param, GenericArgument& argument)
{
    if (!argument.isValue) {
        auto blank = std::make_unique<NamedTypeInfo>();
        blank->name = param->name;
        blank->type = argument.type;
        blank->isAlias = true;
        copy->blanks.push_back(std::move(blank));
        return;
    }
    auto constant = std::make_unique<ConstantInfo>();
    constant->name = param->name;
    constant->decl = param;
    constant->nameRange = param->nameRange;
    constant->typeNode = param->valueType;
    constant->type = argument.type;
    constant->state = 2;
    if (argument.isKnown) {
        const Type* plain = canonical(argument.type);
        const uint64_t bytes = sizeOf(plain);
        auto value = std::make_unique<ConstValue>();
        value->type = plain;
        value->bits = static_cast<uint64_t>(argument.value) & (bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (bytes * 8)) - 1);
        auto item = std::make_unique<CompileTimeItem>();
        item->kind = CompileTimeItem::Kind::constant;
        item->node = param;
        item->type = argument.type;
        item->value = value.get();
        item->evaluated = true;
        constant->item = item.get();
        if (isInteger(plain) || isSubrange(plain)) {
            // What index checks are proven from (ranges.cpp).
            auto literal = model_.syntheticNodes.make<IntegerLiteral>(param->range);
            literal->text = argument.text;
            literal->negative = argument.value < 0;
            literal->value = argument.value < 0 ? static_cast<uint64_t>(-(argument.value + 1)) + 1 : static_cast<uint64_t>(argument.value);
            constant->value = literal;
        }
        model_.constValues.push_back(std::move(value));
        copy->valueItems.push_back(std::move(item));
    }
    argument.constant = constant.get();
    copy->values.push_back(std::move(constant));
}

const Analyzer::GenericType* Analyzer::sameBlock(const std::string& name) const
{
    if (lookupCopy_ == nullptr) {
        return nullptr;
    }
    const auto found = std::find_if(generics_.begin(), generics_.end(),
                                    [&](const auto& each) { return each->block == lookupCopy_->block && each->name == name; });
    return found != generics_.end() ? found->get() : nullptr;
}

const Analyzer::GenericType* Analyzer::genericNamed(const std::string& name, SourceRange range)
{
    const GenericType* generic = sameBlock(name);
    return generic != nullptr ? generic : lookupName(name, range).generic;
}

bool Analyzer::namesBlank(const Node* node) const
{
    auto name = nodeCast<TypeName>(node);
    return name != nullptr && lookupCopy_ != nullptr &&
           std::any_of(lookupCopy_->blanks.begin(), lookupCopy_->blanks.end(), [&](const auto& blank) { return blank->name == name->name; });
}

// Values a block doesn't know while it's checked on its own all count as one: which are equal shows at the uses.
std::vector<std::string> Analyzer::identities(const std::vector<GenericArgument>& arguments) const
{
    std::vector<std::string> result;
    for (const GenericArgument& argument : arguments) {
        result.push_back(!argument.isValue ? typeIdentity(argument.type, model_) : argument.isKnown ? std::to_string(argument.value) : "?");
    }
    return result;
}

const GenericCopy* Analyzer::knownCopy(const Node* pattern, const std::vector<GenericArgument>& arguments) const
{
    const auto found = copiesByTypes_.find({pattern, identities(arguments)});
    return found != copiesByTypes_.end() ? found->second : nullptr;
}

GenericCopy* Analyzer::newCopy(const Node* use, const GenericItem& generic, const Node* pattern, const std::vector<GenericArgument>& arguments,
                               const std::string& name, CopyFor purpose)
{
    constexpr int maxDepth = 50;
    constexpr size_t maxCopies = 1000;
    // A type worked out for a send (typeWith) is that send's.
    const GenericCopy* from = lookupCopy_;
    if (from != nullptr && from->number == 0) {
        use = from->use;
        from = from->neededBy;
    }
    const int depth = from == nullptr ? 1 : from->depth + 1;
    if (depth > maxDepth || model_.genericCopies.size() >= maxCopies) {
        reportTooManyCopies(use, pattern, name);
        return nullptr;
    }
    auto owned = std::make_unique<GenericCopy>();
    GenericCopy* copy = owned.get();
    copy->block = generic.block;
    copy->number = static_cast<uint32_t>(model_.genericCopies.size() + 1);
    // An interface file's uses are the business of the `import`.
    copy->use = importing() && currentImport_ != nullptr ? currentImport_ : use;
    copy->home = generic.origin.module;
    copy->lineShift = generic.lineShift;
    copy->isExported = generic.origin.module != nullptr || generic.origin.exported;
    copy->settings = generic.settings;
    copy->neededBy = from;
    copy->depth = depth;
    copy->isOwn = purpose != CopyFor::use;
    copy->arguments = arguments;
    for (size_t i = 0; i < arguments.size(); ++i) {
        addBlank(copy, static_cast<const GenericParam*>(generic.block->params[i]), copy->arguments[i]);
    }
    model_.genericCopies.push_back(std::move(owned));
    // The items of a block share its blanks, so one of them reads what these need.
    if ((isBlockCheck_ || pattern->kind == NodeKind::extendsDecl) && purpose != CopyFor::block) {
        copyRequirements(copy);
    }
    copiesByTypes_[{pattern, identities(arguments)}] = copy;
    return copy;
}

const GenericCopy* Analyzer::copyType(const Node* use, const GenericType& generic, const std::vector<GenericArgument>& arguments, CopyFor purpose)
{
    if (const GenericCopy* known = knownCopy(generic.decl, arguments)) {
        return known;
    }
    if (tooManyCopies_) {
        return nullptr;
    }
    // `Vector of: int32`, `Pair of: [string, n.Date]`: what a program would write for it at the unit's top level.
    std::string name = generic.name + " of: ";
    auto spelled = [&](const GenericArgument& argument, bool grouped) {
        return argument.isValue ? argument.text : qualifiedTypeName(argument.type, model_, grouped);
    };
    if (arguments.size() == 1) {
        name += spelled(arguments[0], true);
    }
    else {
        for (size_t i = 0; i < arguments.size(); ++i) {
            name += (i == 0 ? "[" : ", ") + spelled(arguments[i], false);
        }
        name += "]";
    }
    if (name.size() > kMaxTypeName) {
        limitTypeName(use, types_.distinct(types_.int32(), name));
        tooManyCopies_ = true;
        return nullptr;
    }
    // The name is in the class's symbols, so no two classes may share it.
    const std::string written = name;
    const std::string unit = (generic.origin.module != nullptr ? generic.origin.module->name : "") + "/";
    for (int n = 2; copyNames_.count(unit + name) != 0 && !isBlockCheck_; ++n) {
        name = written + " #" + std::to_string(n);
    }

    GenericCopy* copy = newCopy(use, generic, generic.decl, arguments, name, purpose);
    if (copy == nullptr) {
        return nullptr;
    }
    copy->pattern = generic.decl;
    copy->patternName = generic.name;
    copyNames_.insert(unit + name);
    Node* decl = cloneTree(model_.copiedNodes, generic.decl, copy->number);
    copy->tree = decl;

    // This unit compiles it, wherever the block and the use are.
    const bool exporting = exporting_;
    ModuleInfo* const module = unitModule_;
    ProgramInfo* const program = unitProgram_;
    exporting_ = false;
    unitModule_ = nullptr;
    unitProgram_ = &model_.program;
    {
        LookupScope scope(*this, Origin{nullptr, false, "", copy});
        if (auto record = nodeCast<RecordDecl>(decl)) {
            record->name = name;
            declareRecord(record);
            copy->record = model_.records.back().get();
        }
        else if (auto enumDecl = nodeCast<EnumDecl>(decl)) {
            enumDecl->name = name;
            declareEnum(enumDecl);
            copy->enumInfo = model_.enums.back().get();
        }
        else {
            auto classDecl = static_cast<ClassDecl*>(decl);
            classDecl->name = name;
            declareClass(classDecl);
            copy->classInfo = model_.classes.back().get();
        }
    }
    exporting_ = exporting;
    unitModule_ = module;
    unitProgram_ = program;
    return copy;
}

const Node* Analyzer::unitUse(const Node* use) const
{
    for (const GenericCopy* copy = lookupCopy_; copy != nullptr; copy = copy->neededBy) {
        use = copy->use;
    }
    return use;
}

void Analyzer::reportTooManyCopies(const Node* use, const Node* pattern, const std::string& name)
{
    tooManyCopies_ = true;
    // Said in full, so it goes straight to where the unit asks for the first of them.
    const SourceRange at = unitUse(use)->range;
    // The first of them say best what repeats.
    std::vector<const GenericCopy*> chain;
    for (const GenericCopy* copy = lookupCopy_; copy != nullptr; copy = copy->neededBy) {
        if (copy->pattern == pattern || copy->extension == pattern) {
            chain.push_back(copy);
        }
    }
    if (chain.size() < 2) {
        diagnostics_.error(at, "sema.genericTooDeep", "filling in this unit's generic blocks makes too many types; '" + name + "' is one more than it may");
        return;
    }
    if (pattern->kind == NodeKind::extendsDecl) {
        const GenericCopy* first = chain.back();
        // What arguments filled in too, since the receiver can stay the same.
        auto named = [&](const GenericCopy* copy) {
            std::string text = "'" + typeName(copy->extended) + "'";
            for (size_t i = 0; copy->isFromArguments && i < copy->arguments.size(); ++i) {
                text += std::string(i == 0 ? " with " : ", ") + static_cast<const GenericParam*>(copy->block->params[i])->name + " '" + typeName(copy->arguments[i].type) + "'";
            }
            return text;
        };
        diagnostics_.error(at, "sema.genericTooDeep",
              "'" + first->selector + "' never stops needing more types: for " + named(first) + " it needs the one for " +
                  named(chain[chain.size() - 2]) + ", and so on");
        return;
    }
    const std::string& generic = chain.back()->patternName;
    const std::string kind = pattern->kind == NodeKind::classDecl ? "classes" : pattern->kind == NodeKind::recordDecl ? "records" : "enums";
    diagnostics_.error(at, "sema.genericTooDeep",
          "'" + generic + "' never stops needing more " + kind + ": '" + chain.back()->name() + "' needs '" + chain[chain.size() - 2]->name() +
              "', and so on; use '" + generic + "' with the same blanks inside itself");
}

}

namespace bob::sema {

void reportCopiesAtUses(const SemanticModel& model, DiagnosticEngine& diagnostics)
{
    const std::vector<Diagnostic>& found = diagnostics.diagnostics();
    if (std::none_of(found.begin(), found.end(), [](const Diagnostic& each) { return each.range.copy != 0; })) {
        return;
    }
    std::vector<Diagnostic> result;
    std::unordered_set<const GenericCopy*> failed;
    for (Diagnostic each : found) {
        if (each.range.copy == 0) {
            result.push_back(std::move(each));
            continue;
        }
        const GenericCopy* copy = model.genericCopies[each.range.copy - 1].get();
        const SourceRange inBlock = each.range;
        each.range.copy = 0;
        if (each.severity != Severity::error && copy->home != nullptr) {
            continue;   // its module's to hear
        }
        if (each.severity != Severity::error) {
            // A warning about the block's code: once, however many copies there are. Its text may name the copy.
            const bool isKnown = std::any_of(result.begin(), result.end(), [&](const Diagnostic& other) {
                return other.range.begin == each.range.begin && other.range.end == each.range.end && other.code == each.code;
            });
            if (!isKnown) {
                result.push_back(std::move(each));
            }
            continue;
        }
        // What else is wrong in the same class usually follows from the first.
        if (!failed.insert(copy).second) {
            continue;
        }
        const GenericCopy* asked = copy;
        while (asked->neededBy != nullptr) {
            asked = asked->neededBy;
        }
        std::string message = asked->pattern != nullptr ? "'" + asked->name() + "' can't be made: "
                                                          : "'" + typeName(asked->extended) + "' can't have '" + asked->selector + "': ";
        if (asked != copy && copy->pattern != nullptr) {
            const std::string& needed = copy->name();
            message += "it needs " + (needed.size() > 200 ? "another '" + copy->patternName + "'" : "'" + needed + "'") + ", and there ";
        }
        else if (asked != copy) {
            message += "it needs '" + copy->selector + "' for '" + typeName(copy->extended) + "', and there ";
        }
        const std::string where = copy->pattern != nullptr ? "'" + copy->patternName + "'" : "the extension of '" + typeName(copy->extended) + "'";
        message += each.message;
        if (copy->home != nullptr) {
            // Its source isn't the file diagnostics are shown in.
            const SourcePlace place = placeOf(model, nullptr, inBlock);
            message += " (in " + where + ", " + place.file->path() + ":" + std::to_string(place.at.line) + ")";
        }
        Diagnostic atUse{Severity::error, asked->use->range, each.code, message, {}};
        result.push_back(std::move(atUse));
        if (copy->home != nullptr) {
            continue;
        }
        result.push_back({Severity::note, each.range, each.code, "the problem is here in " + where, {}});
    }
    diagnostics.replace(std::move(result));
}

}
