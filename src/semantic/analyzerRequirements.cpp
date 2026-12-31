// What a generic block requires of its blanks (docs/bob-proposal-generics.md §3.3). Each block is
// checked once on its own: an analysis of the whole unit with a model of its own, in which every
// generic class is filled in with its own blanks, types that understand only what `requires` lists.
// The same analysis finds the uses whose types don't fit. Its model is then thrown away, or kept beside
// the real one for tools, so a `TypeKind::blank` never reaches anything after the analyzer.

#include "analyzerInternal.h"
#include "ast/astClone.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

bool isInside(SourceRange range, const Node* node)
{
    return range.begin >= node->range.begin && range.end <= node->range.end;
}

std::string joined(const std::string& selector, const std::vector<std::string>& types)
{
    const std::vector<std::string> parts = selectorParts(selector);
    std::string text;
    for (size_t i = 0; i < parts.size(); ++i) {
        text += (i == 0 ? "" : " ") + parts[i] + (i < types.size() ? " " + types[i] : "");
    }
    return parts.empty() || parts.size() < types.size() ? selector : text;
}

}

// ---------------------------------------------------------------------------
// The declaration

bool Analyzer::checkBlankNames(const GenericDecl* block)
{
    // Types that aren't in the TypeTable by name until a program mentions them.
    static const std::set<std::string> later{"cFunction", "ComApartment", "ContractFailure", "ContractPart", "FieldMeta", "File", "FileMode", "InterruptFrame", "IoError", "Library",
                                             "MessageMeta", "NativeThread", "Target", "TargetArchitecture", "TargetOs", "TargetProfile", "Task", "ThreadOptions", "ThreadPriority", "TraceKind", "TraceStep"};
    bool ok = true;
    std::unordered_set<std::string> blanks;
    for (const Node* node : block->params) {
        auto param = static_cast<const GenericParam*>(node);
        blanks.insert(param->name);
        const std::vector<Declaration> known = declarationsNamed(param->name);
        const bool isOwnType = std::any_of(known.begin(), known.end(), [](const Declaration& each) {
            return each.isType() && each.origin->module == nullptr && each.origin->space.empty();
        });
        if (isOwnType || types_.builtin(param->name) != nullptr || later.count(param->name) != 0) {
            error(param->nameRange, "sema.invalidBlankName", "'" + param->name + "' is already a type; choose another name for the blank, such as '" + (param->name == "T" ? "Item" : "T") + "'");
            ok = false;
        }
    }
    if (!ok) {
        return false;   // what follows would only say it again
    }

    std::set<std::pair<const Node*, std::string>> assigned;   // in a message, by its first assignment
    auto declare = [&](const std::string& name, SourceRange range) {
        if (blanks.count(name) != 0) {
            error(range, "sema.invalidBlankName", "'" + name + "' is a blank of this generic block; choose another name");
            ok = false;
        }
    };
    auto startOf = [](SourceRange range, const std::string& name) {
        range.end = range.begin + static_cast<uint32_t>(name.size());
        return range;
    };
    struct Item {
        const Node* node = nullptr;
        const Node* message = nullptr;
    };
    std::vector<Item> pending;
    for (auto item = block->items.rbegin(); item != block->items.rend(); ++item) {
        pending.push_back({*item, nullptr});
    }
    while (!pending.empty()) {
        auto [node, message] = pending.back();
        pending.pop_back();
        // A type's own name was compared with the blanks above, and a tuple's parts are only ever read after a dot.
        if (auto member = nodeCast<EnumMember>(node)) {
            declare(member->name, member->nameRange);
        }
        else if (auto field = nodeCast<FieldDecl>(node)) {
            declare(field->name, field->nameRange);
        }
        else if (auto decl = nodeCast<MessageDecl>(node)) {
            message = decl;
            if (decl->messageKind == MessageKind::unary) {
                declare(decl->selector, decl->selectorRange);
            }
        }
        else if (auto part = nodeCast<MessageParam>(node)) {
            const std::string label = part->label.substr(0, part->label.find(':'));
            declare(label, startOf(part->labelRange, label));
            declare(part->name, part->nameRange);
        }
        else if (auto blockParam = nodeCast<BlockParam>(node)) {
            declare(blockParam->name, startOf(blockParam->range, blockParam->name));
        }
        else if (auto variable = nodeCast<VariableDecl>(node)) {
            declare(variable->name, variable->nameRange);
        }
        else if (auto element = nodeCast<PatternElement>(node)) {
            declare(element->name, element->nameRange);
        }
        else if (auto loop = nodeCast<ForStmt>(node)) {
            declare(loop->variable, loop->variableRange);
        }
        else if (auto assignment = nodeCast<Assignment>(node)) {
            // `size := 1;` would declare it.
            auto target = nodeCast<Identifier>(assignment->target);
            if (target != nullptr && assigned.insert({message, target->name}).second) {
                declare(target->name, target->range);
            }
        }
        const ChildList children = childrenOf(node);
        for (auto child = children.rbegin(); child != children.rend(); ++child) {
            pending.push_back({child->node, message});
        }
    }
    return ok;
}

bool Analyzer::checkRequires(const GenericDecl* block)
{
    bool ok = true;
    auto problem = [&](SourceRange range, const char* code, const std::string& message) {
        error(range, code, message);
        ok = false;
    };
    std::unordered_set<std::string> seen;
    for (const Node* item : block->items) {
        auto requirement = nodeCast<RequiresDecl>(item);
        if (requirement == nullptr) {
            continue;
        }
        const std::string& name = requirement->param;
        for (const Attribute* attribute : requirement->attributes) {
            misplacedAttribute(attribute, "the attribute '@[" + attribute->name + "]' on a 'requires' block");
            ok = false;
        }
        const auto param = std::find_if(block->params.begin(), block->params.end(),
                                        [&](const Node* node) { return static_cast<const GenericParam*>(node)->name == name; });
        if (param != block->params.end() && static_cast<const GenericParam*>(*param)->valueType != nullptr) {
            problem(requirement->paramRange, "sema.invalidRequirement", "'" + name + "' is a value, and 'requires' says which messages a type must have");
        }
        else if (param == block->params.end()) {
            problem(requirement->paramRange, "sema.unknownType", "'" + name + "' isn't one of this generic block's blanks");
        }
        else if (!seen.insert(name).second) {
            problem(requirement->paramRange, "sema.redeclared", "this block already has a 'requires " + name + "'; put all it needs in one");
        }
        else if (requirement->base != nullptr) {
            ok = checkRequiredClass(block, requirement) && ok;
        }
        std::unordered_set<std::string> selectors;
        for (const Node* node : requirement->messages) {
            auto message = static_cast<const MessageDecl*>(node);
            if (!selectors.insert(message->selector).second) {
                problem(message->selectorRange, "sema.redeclared", "'" + message->selector + "' is already required");
            }
            if (message->body != nullptr) {
                problem(message->selectorRange, "sema.invalidRequirement", "'requires' only says which messages '" + name + "' must have; end this one with ';'");
            }
            if (message->unsafe || !message->attributes.empty()) {
                problem(message->selectorRange, "sema.invalidRequirement", "a required message is a plain one, with no attributes and not 'unsafe'");
            }
        }
    }
    return ok;
}

// The unit's types are declared but not resolved yet, so an alias is followed as it's written.
bool Analyzer::checkRequiredClass(const GenericDecl* block, const RequiresDecl* requirement)
{
    const Node* const base = requirement->base;
    auto notYet = [&](const std::string& what) {
        unsupported(base, what + " in 'requires'", "a later step of generics");
        return false;
    };
    const auto named = nodeCast<TypeName>(base);
    if (named != nullptr && std::any_of(block->params.begin(), block->params.end(), [&](const Node* node) {
            return static_cast<const GenericParam*>(node)->name == named->name;
        })) {
        return notYet("a blank");
    }
    Origin origin = currentOrigin();
    std::unordered_set<const Node*> followed;
    for (const Node* node = base; node != nullptr && followed.insert(node).second;) {
        LookupScope scope(*this, origin);
        auto name = nodeCast<TypeName>(node);
        auto message = nodeCast<TypeMessage>(node);
        auto generic = message != nullptr ? nodeCast<TypeName>(message->receiver) : name;
        const Declaration declared = generic != nullptr ? lookupName(generic->name, node == base ? generic->range : SourceRange{}) : Declaration{};
        if (declared.generic != nullptr && declared.generic->decl->kind == NodeKind::classDecl) {
            return notYet("a generic class");
        }
        if (name == nullptr) {
            break;
        }
        if (declared.record != nullptr) {
            return notYet("a record");
        }
        if (const ClassInfo* info = declared.classInfo) {
            if (info->isProtocol || info->decl == nullptr) {
                return notYet(info->isProtocol ? "a protocol" : "one of bob's own classes");
            }
            if (requirement->messages.empty()) {
                const std::string text = name->name;
                error(requirement, "sema.invalidRequirement",
                      "'requires " + requirement->param + ": " + text + "' lists no messages, so '" + requirement->param + "' would do no more than a plain '" + text +
                          "'; take a '" + text + "' instead of a blank");
                return false;
            }
            return true;
        }
        if (declared.named == nullptr || !declared.named->isAlias || declared.named->decl == nullptr) {
            break;
        }
        node = declared.named->decl->type;
        origin = declared.named->origin;
    }
    const Type* type = resolveType(base);
    if (type != types_.error()) {
        error(base, "sema.invalidRequirement", "'requires " + requirement->param + ": …' names a class, and '" + typeName(type) + "' isn't one");
    }
    return false;
}

// ---------------------------------------------------------------------------
// The analysis of the blocks

void Analyzer::checkBlocks()
{
    auto model = std::make_unique<SemanticModel>();
    DiagnosticEngine diagnostics;
    Analyzer blocks(*model, diagnostics, options_);
    blocks.isBlockCheck_ = true;
    blocks.run(unit_);

    const std::vector<Diagnostic>& found = diagnostics.diagnostics();
    for (size_t i = 0; i < found.size(); ++i) {
        Diagnostic each = found[i];
        // A class filled in with real types is checked in the real analysis.
        if (each.range.copy != 0 && !model->genericCopies[each.range.copy - 1]->isOwn) {
            continue;
        }
        each.range.copy = 0;
        const std::vector<GenericItem*> items = genericItems();
        const auto inBlock = std::find_if(items.begin(), items.end(), [&](const GenericItem* generic) {
            return generic->origin.module == nullptr && isInside(each.range, generic->block);
        });
        // The last checks look at the whole unit; what they find outside a block is the real analysis's.
        if ((each.severity != Severity::error || i >= blocks.firstUnitWide_) && inBlock == items.end()) {
            continue;
        }
        if (each.severity == Severity::warning) {
            diagnostics_.warning(each.range, each.code, each.message, each.fixIts);
            continue;
        }
        if (each.severity != Severity::error) {
            diagnostics_.report(each.severity, each.range, each.code, each.message);
            continue;
        }
        diagnostics_.error(each.range, each.code, each.message, each.fixIts);
        if (inBlock != items.end()) {
            const GenericDecl* failed = (*inBlock)->block;
            for (GenericItem* generic : items) {
                generic->isBuilt = generic->isBuilt && generic->block != failed;
            }
        }
    }
    // Reported already, so nothing more is said about them.
    for (ast::NodeId use : blocks.unfitUses_) {
        genericUses_[use] = types_.error();
    }
    if (options_.forTools) {
        blocks.describeForTools();
        model_.blockModel = std::move(model);
    }
}

void Analyzer::describeForTools()
{
    for (const auto& [blank, messages] : blankMessages_) {
        for (const RequiredMessage& message : messages) {
            model_.blankMessages[blank].push_back({message.decl, message.result});
        }
    }
    if (genericExtensions_.size() == coreExtensions_) {
        return;
    }
    std::unordered_set<const Type*> types;
    auto add = [&](const Type* type) {
        type = type != nullptr ? canonical(type) : nullptr;
        type = type != nullptr && type->kind == TypeKind::meta && type->instance != nullptr ? canonical(type->instance) : type;
        if (type != nullptr && isValueType(type) && !type->pending) {
            types.insert(type);
        }
    };
    for (const auto& [node, type] : model_.expressionTypes) {
        add(type);
    }
    for (const auto& local : model_.locals) {
        add(local->type);
    }
    for (const Type* type : types) {
        for (size_t i = coreExtensions_; i < genericExtensions_.size(); ++i) {
            const auto& extension = genericExtensions_[i];
            std::vector<GenericArgument> arguments;
            if (!extension->isBuilt || extendedType(*extension, type, arguments) == nullptr) {
                continue;
            }
            for (const Node* member : extension->decl->members) {
                if (auto message = nodeCast<MessageDecl>(member)) {
                    model_.genericOffers[type].push_back(message);
                }
            }
        }
    }
}

void Analyzer::muteOutsideBlocks()
{
    if (isBlockCheck_) {
        diagnostics_.mute(lookupCopy_ == nullptr || !lookupCopy_->isOwn);
    }
}

// In the analysis of the blocks only their own code is checked for itself; the rest just as far as that needs it.
bool Analyzer::isChecked(const Origin& origin) const
{
    return !isBlockCheck_ || (origin.copy != nullptr && origin.copy->isOwn);
}

void Analyzer::copyBlocks(const std::vector<UnitItem>& items)
{
    uint64_t blanks = 0;
    for (const UnitItem& item : items) {
        auto block = nodeCast<GenericDecl>(item.node);
        if (block == nullptr) {
            continue;
        }
        std::vector<GenericArgument> arguments;
        for (const Node* node : block->params) {
            auto param = static_cast<const GenericParam*>(node);
            GenericArgument& argument = arguments.emplace_back();
            argument.isValue = param->valueType != nullptr;
            argument.isKnown = !argument.isValue;
            const bool hasClass = std::any_of(block->items.begin(), block->items.end(), [&](const Node* each) {
                auto requirement = nodeCast<RequiresDecl>(each);
                return requirement != nullptr && requirement->base != nullptr && requirement->param == param->name;
            });
            ++blanks;
            argument.type = argument.isValue ? valueParams_[param]
                            : hasClass       ? addBlankClass(param->name, blanks)
                                             : types_.addBlank(param->name, blanks, missingForKey(block, param->name).empty());
            argument.text = param->name;
        }
        bool first = true;
        for (const Node* node : block->items) {
            const auto extension = std::find_if(genericExtensions_.begin(), genericExtensions_.end(), [&](const auto& each) { return each->decl == node; });
            if (extension != genericExtensions_.end() && (*extension)->isBuilt) {
                (*extension)->own = copyExtension(node, **extension, arguments, nullptr, "", first ? CopyFor::firstOfBlock : CopyFor::block);
                if ((*extension)->own == nullptr) {
                    return;
                }
                first = false;
                continue;
            }
            const auto generic = std::find_if(generics_.begin(), generics_.end(), [&](const auto& each) { return each->decl == node; });
            if (generic == generics_.end() || !(*generic)->isBuilt) {
                continue;
            }
            if (copyType(node, **generic, arguments, first ? CopyFor::firstOfBlock : CopyFor::block) == nullptr) {
                return;
            }
            first = false;
        }
    }
}

std::vector<std::string> Analyzer::missingForKey(const GenericDecl* block, const std::string& param)
{
    const bool wasMuted = diagnostics_.isMuted();
    diagnostics_.mute(true);   // the types are read again by readRequirement, which reports
    auto answers = [&](const MessageDecl* message, const Type* type) { return message->returnType != nullptr && canonical(resolveType(message->returnType)) == type; };
    bool hasEquals = false;
    bool hasHash = false;
    for (const Node* item : block->items) {
        auto requirement = nodeCast<RequiresDecl>(item);
        if (requirement == nullptr || requirement->param != param) {
            continue;
        }
        for (const Node* node : requirement->messages) {
            auto message = static_cast<const MessageDecl*>(node);
            if (message->selector == "=") {
                auto other = nodeCast<TypeName>(static_cast<const MessageParam*>(message->params[0])->type);
                hasEquals = other != nullptr && other->name == param && answers(message, types_.boolType());
            }
            else if (message->selector == "hash") {
                hasHash = answers(message, types_.integer(64, false));
            }
        }
    }
    diagnostics_.mute(wasMuted);
    if (!wasMuted) {
        diagnostics_.forgetMuted();
    }
    std::vector<std::string> missing;
    if (!hasEquals) {
        missing.push_back("msg = (other: " + param + ") -> bool;");
    }
    if (!hasHash) {
        missing.push_back("msg hash -> uint64;");
    }
    return missing;
}

const Type* Analyzer::addBlankClass(const std::string& name, uint64_t number)
{
    auto info = std::make_unique<ClassInfo>();
    info->name = name;
    info->unitName = model_.program.name;
    info->blankNumber = number;
    info->resolved = true;
    info->type = types_.addClass(info.get());
    model_.blankClasses.push_back(std::move(info));
    return model_.blankClasses.back()->type;
}

void Analyzer::resolveBlankClasses()
{
    for (size_t i = 0; i < model_.genericCopies.size(); ++i) {
        const GenericCopy* copy = model_.genericCopies[i].get();
        if (!copy->isOwn) {
            continue;
        }
        LookupScope scope(*this, Origin{nullptr, false, "", copy});
        for (const RequiresDecl* requirement : copy->requirements) {
            const Type* const type = filledIn(copy, requirement->param);
            if (requirement->base == nullptr || !isBlankClass(type)) {
                continue;
            }
            const Type* const base = canonical(resolveType(requirement->base));
            if (!isClass(base) || base->classInfo->blankNumber != 0) {
                continue;   // reported by checkRequiredClass
            }
            ClassInfo* const info = type->classInfo;
            resolveClass(base->classInfo);
            info->superclass = base->classInfo;
            info->fields = info->superclass->fields;
            info->isShareable = info->superclass->isShareable;
            info->extensionsInside = info->superclass->extensionsInside;
            info->isSynchronized = info->superclass->isSynchronized;
            info->executor = info->superclass->executor;
        }
    }
}

void Analyzer::completeBlankClasses()
{
    for (const auto& info : model_.blankClasses) {
        if (info->superclass != nullptr) {
            info->openBelow = info->superclass->openBelow;
            info->slotSelectors = info->superclass->slotSelectors;
            info->vtable = info->superclass->vtable;
        }
    }
}

void Analyzer::copyRequirements(GenericCopy* copy)
{
    for (const Node* item : copy->block->items) {
        if (item->kind == NodeKind::requiresDecl) {
            copy->requirements.push_back(static_cast<const RequiresDecl*>(cloneTree(model_.copiedNodes, item, copy->number)));
        }
    }
}

const Type* Analyzer::filledIn(const GenericCopy* copy, const std::string& param)
{
    for (const auto& blank : copy->blanks) {
        if (blank->name == param) {
            return blank->type;
        }
    }
    return types_.error();
}

Analyzer::RequiredMessage Analyzer::readRequirement(const MessageDecl* decl)
{
    auto read = [&](const Node* node) {
        const Type* type = resolveType(node);
        if (type->pending || type->kind == TypeKind::blockToInfer) {
            error(node, "sema.invalidRequirement", "write the type out in full, such as 'array of: int32' or 'block { int32 -> bool }'");
            return types_.error();
        }
        requireValueType(node, type);
        return type;
    };
    RequiredMessage required{decl, {}, types_.voidType()};
    for (const Node* node : decl->params) {
        required.params.push_back(read(static_cast<const MessageParam*>(node)->type));
    }
    if (decl->returnType != nullptr) {
        required.result = read(decl->returnType);
    }
    return required;
}

void Analyzer::readRequirements()
{
    for (const auto& copy : model_.genericCopies) {
        if (!copy->isOwn) {
            continue;
        }
        LookupScope scope(*this, Origin{nullptr, false, "", copy.get()});
        for (const RequiresDecl* requirement : copy->requirements) {
            const Type* const blank = filledIn(copy.get(), requirement->param);
            std::vector<RequiredMessage> messages;
            for (const Node* node : requirement->messages) {
                RequiredMessage required = readRequirement(static_cast<const MessageDecl*>(node));
                if (!isBlankClass(blank) || !baseHas(blank->classInfo->superclass, required)) {
                    messages.push_back(std::move(required));
                }
            }
            blankMessages_[blank] = std::move(messages);
        }
    }
}

// Whether `View` itself has what `requires M: View { … }` lists. If it has one of that name no class below it could
// fit with, that's reported.
bool Analyzer::baseHas(const ClassInfo* base, const RequiredMessage& required)
{
    if (base == nullptr || isWrong(required)) {
        return false;
    }
    CheckingApart apart(*this);
    const bool wasMuted = diagnostics_.isMuted();
    diagnostics_.mute(true);
    const std::string why = whyNotUnderstood(base->type, required);
    diagnostics_.mute(wasMuted);
    if (!wasMuted) {
        diagnostics_.forgetMuted();
    }
    const std::string& selector = required.decl->selector;
    const FieldInfo* const field = base->field(isSetterSelector(selector) ? setterField(selector) : selector);
    if (!why.empty() && (base->lookup(selector) != nullptr || (field != nullptr && field->isPublic))) {
        error(required.decl->selectorRange, "sema.invalidRequirement", "no class that inherits '" + base->name + "' fits: 'requires' lists " + why);
    }
    return why.empty();
}

bool Analyzer::isWrong(const RequiredMessage& required) const
{
    return required.result == types_.error() || std::count(required.params.begin(), required.params.end(), types_.error()) != 0;
}

void Analyzer::finishBlockCheck()
{
    for (size_t i = 0; i < model_.messages.size(); ++i) {
        MessageInfo* const message = model_.messages[i].get();
        if ((message->owner != nullptr || message->extension != nullptr) && (!message->isRequired || message->contractOnly) && message->decl != nullptr &&
            isChecked(message->origin)) {
            ensureChecked(message);
        }
    }
    checkFits();
    checkExtensionClashes();
    firstUnitWide_ = diagnostics_.diagnostics().size();
    diagnostics_.mute(false);
    finalizePendingContainers();
    resolvePendingDefers(nullptr, false);
    checkFailingMessages();
    checkUnbuildable();
    if (diagnostics_.errorCount() == 0) {
        checkExecutors();
    }
    if (diagnostics_.errorCount() == 0) {
        checkConstantTraps();
    }
    if (diagnostics_.errorCount() == 0) {
        checkUnusedLocals();
        findKeptBlocks(model_, diagnostics_, sourceText(), isBlockCheck_);
    }
}

// ---------------------------------------------------------------------------
// The blanks in a block's code

// The blank that keeps `type` from having a default (`T`, `[T, int32]`, `array of: T by: …`, an enum whose first
// member carries a `T`), or null. A record starts as zeros, and what can't isn't allowed in one.
const Type* Analyzer::blankWithoutDefault(const Type* type) const
{
    type = canonical(type);
    if (type == nullptr || isBlank(type)) {
        return type;
    }
    if (type->kind == TypeKind::fixedArray) {
        return blankWithoutDefault(type->inner);
    }
    if (type->kind == TypeKind::payloadEnum) {
        return blankWithoutDefault(type->enumInfo->members.front().payload);
    }
    if (isTuple(type)) {
        for (const FieldInfo& field : type->record->fields) {
            if (const Type* blank = blankWithoutDefault(field.type)) {
                return blank;
            }
        }
    }
    return nullptr;
}

std::string Analyzer::blankCanBe(const Type* blank)
{
    blank = canonical(blank);
    return "'" + blank->name + "' can be any " + (isBlankClass(blank) ? "class that inherits '" + blank->classInfo->superclass->name + "'" : std::string("type"));
}

std::string Analyzer::blankHasNoDefault(const Type* blank)
{
    return blankCanBe(blank) + ", and not every " + (isBlankClass(blank) ? "one can be made without values" : "type has a default") + "; use '" + canonical(blank)->name +
           "?' to start with nil";
}

// A message to a value of type `T`, or to `T` itself; null if the receiver is neither, or a blank's class has it.
const Type* Analyzer::checkBlankSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments, SourceRange selectorRange)
{
    const Type* type = canonical(receiver);
    const Type* named = type->kind == TypeKind::meta && type->instance != nullptr ? canonical(type->instance) : nullptr;
    const bool toType = isBlank(named) || isBlankClass(named);
    const bool isOfClass = isBlankClass(type);
    if (!toType && !isBlank(type) && !isOfClass) {
        return nullptr;
    }
    if (!toType) {
        for (const RequiredMessage& required : blankMessages_[type]) {
            if (required.decl->selector == selector) {
                model_.requiredSends[send->id] = required.decl;
                for (size_t i = 0; i < arguments.size(); ++i) {
                    checkArgument(arguments[i], required.params[i]);
                }
                return required.result;
            }
        }
    }
    if (isOfClass) {
        return nullptr;
    }
    for (const Node* argument : arguments) {
        check(argument, nullptr);
    }
    const std::string name = toType ? named->name : type->name;
    error(selectorRange, "sema.notRequired",
          toType ? blankCanBe(named) + ", so it takes no messages itself; only its values do" + (isBlank(named) ? ", those in 'requires " + name + " { … }'" : "")
                 : "'" + name + "' can be any type, and not every type has '" + selector + "'; if this " + (lookupCopy_ != nullptr && lookupCopy_->extension != nullptr ? "extension" : "class") + " needs it, list it in 'requires " + name + " { … }'");
    return types_.error();
}

// `value start` where a record fills in the blank: its field is what `requires` lists. Only the blanks' own code can say
// that; for any other record in the block it's an error, found when the block is checked on its own.
const FieldInfo* Analyzer::requiredField(const Type* type, const std::string& selector) const
{
    if (!isInFilledCopy() || type->kind != TypeKind::record || type->record->isTuple || type->record->isUnion) {
        return nullptr;
    }
    return type->record->field(selector);
}

// ---------------------------------------------------------------------------
// The uses

// `@[weak] target: M?` in a class whose `M` isn't filled in with a class. True if so, and reported once for each copy.
bool Analyzer::refuseHeldBlank(const Node* declaration, const Type* type, const Attribute* attribute)
{
    const GenericCopy* copy = lookupCopy_;
    if (copy == nullptr || copy->isOwn) {
        return false;
    }
    auto field = nodeCast<FieldDecl>(declaration);
    auto variable = nodeCast<VariableDecl>(declaration);
    const Node* written = field != nullptr ? field->type : variable != nullptr ? variable->type : nullptr;
    if (auto optional = nodeCast<OptionalType>(written)) {
        written = optional->inner;
    }
    auto name = nodeCast<TypeName>(written);
    if (written == nullptr && isReference(canonical(type))) {
        return false;
    }
    for (size_t i = 0; i < copy->arguments.size(); ++i) {
        const GenericArgument& argument = copy->arguments[i];
        const std::string& blank = static_cast<const GenericParam*>(copy->block->params[i])->name;
        if (argument.isValue) {
            continue;
        }
        const Type* filled = canonical(argument.type);
        const Type* held = canonical(type);
        // `@[weak] seen := m;` has only its value's type to go by.
        const bool isIt = written != nullptr ? name != nullptr && name->name == blank : held == filled || (isOptional(held) && canonical(held->inner) == filled);
        if (!isIt) {
            continue;
        }
        if (isClass(filled) || isBlank(filled)) {
            return false;
        }
        if (!refusedCopies_.insert(copy).second) {
            return true;
        }
        const std::string text = "'" + (copy->pattern != nullptr ? copy->patternName : copy->selector) + "' holds '" + blank + "' " +
                                 (attribute->name == "weak" ? "weakly" : "without owning it") + ", and '" + typeName(argument.type) + "' isn't a class";
        const GenericCopy* from = copy->neededBy;
        if (!isBlockCheck_ && from != nullptr) {
            error(attribute, "sema.invalidOwnership", text);
        }
        else if (isBlockCheck_ == (from != nullptr && from->isOwn) && !importing()) {
            // At the use itself, which says it all. One in another block is found when that is checked.
            const bool wasMuted = diagnostics_.isMuted();
            diagnostics_.mute(false);
            diagnostics_.error(copy->use->range, "sema.invalidOwnership", text);
            diagnostics_.mute(wasMuted);
        }
        return true;
    }
    return false;
}

void Analyzer::checkFits()
{
    std::unordered_map<const GenericCopy*, bool> known;
    for (const auto& [use, copy, from] : usesToFit_) {
        // An exported block can't lean on what importers don't see, whoever fills it in.
        if (const std::string met = from != nullptr && from->isExported ? privatelyMet(copy) : ""; !met.empty()) {
            LookupScope scope(*this, Origin{nullptr, false, "", from});
            reportPrivateUse(use->range, met.substr(1, met.size() - 2));
        }
        auto found = known.find(copy);
        if (found == known.end()) {
            const std::string why = whyUnfit(copy);
            found = known.emplace(copy, why.empty()).first;
            if (!why.empty()) {
                diagnostics_.mute(false);
                error(use, "sema.genericRequirement", why);
            }
        }
        if (!found->second) {
            unfitUses_.push_back(use->id);
        }
    }
}

std::string Analyzer::whyUnfit(const GenericCopy* copy)
{
    CheckingApart apart(*this);
    LookupScope scope(*this, Origin{nullptr, false, "", copy});
    const std::string needs = "'" + (copy->pattern != nullptr ? copy->patternName : copy->selector) + "' needs ";
    const bool wasMuted = diagnostics_.isMuted();
    diagnostics_.mute(true);
    std::string why;
    for (const RequiresDecl* requirement : copy->requirements) {
        const Type* type = filledIn(copy, requirement->param);
        if (requirement->base != nullptr && type != types_.error() && why.empty()) {
            const Type* const base = canonical(resolveType(requirement->base));
            const Type* const given = canonical(type);
            if (isClass(base) && !(isClass(given) && given->classInfo->isKindOf(base->classInfo))) {
                const std::string name = typeName(base);
                why = "a '" + name + "', or a class that inherits it, and '" + typeName(type) + "' " +
                      (isBlank(given) ? "may not be one; write 'requires " + given->name + ": " + name + " { … }' too" : "isn't one");
            }
        }
        // An object or a record isn't a key, even with a `hash` of its own.
        if (requirement->base == nullptr && why.empty() && type != types_.error() && !isBlank(type) && !canBeKey(type) &&
            missingForKey(copy->block, requirement->param).empty()) {
            why = "'" + requirement->param + "' to be a key, and " + whyNotKey(type);
        }
        for (const Node* node : requirement->messages) {
            const RequiredMessage required = readRequirement(static_cast<const MessageDecl*>(node));
            if (isWrong(required)) {
                continue;   // reported in the block
            }
            if (why.empty()) {
                why = whyNotUnderstood(type, required);
            }
        }
    }
    diagnostics_.mute(wasMuted);
    if (!wasMuted) {
        diagnostics_.forgetMuted();
    }
    if (why.empty()) {
        return "";
    }
    const bool isSort = copy->selector == "sort" && model_.isFromCore(Origin{nullptr, false, "", copy});
    return needs + why + (isSort ? "; 'sort:' takes a block that says which of two goes first, as in 'sort: { [a, b] return a rank < b rank; }'" : "");
}

// Sends the message to a parameter of type `type`, as the block's code would, and sees what that gives.
std::string Analyzer::whyNotUnderstood(const Type* type, const RequiredMessage& required)
{
    ast::AstArena& arena = model_.syntheticNodes;
    const MessageDecl* decl = required.decl;
    const std::string& selector = decl->selector;
    const SourceRange at = decl->selectorRange;
    // A message has to be checked where its own errors are heard.
    SendArguments given;
    given.types = required.params;
    MessageInfo* known = fillInExtensions(type, selector, decl, &given).message;
    known = known == nullptr && isClass(type) ? type->classInfo->lookup(selector) : known;
    known = known != nullptr ? known : extensionMessage(type, selector);
    if (known != nullptr && !isBlockCheck_) {
        diagnostics_.mute(false);
        ensureChecked(known);
        diagnostics_.mute(true);
    }
    const ast::NodeId firstNode = arena.nextId();
    // What the send answers; the error type if it isn't understood.
    auto ask = [&](bool readOnly) {
        probes_.push_back(std::make_unique<MessageInfo>());
        MessageInfo* probe = probes_.back().get();
        probe->selector = selector;
        probe->returnType = types_.voidType();
        context_ = FunctionContext{probe, nullptr, &probe->locals, true, 0};
        overflow_ = {OverflowMode::trap};
        unsafeDepth_ = 0;
        scopes_.clear();
        scopeOwners_.clear();
        pushScope();
        auto value = [&](const std::string& name, const Type* valueType) {
            LocalInfo* local = declareLocal(name, valueType, nullptr, {});
            local->isParameter = readOnly;
            local->readOnly = readOnly;
            auto identifier = arena.make<Identifier>(at);
            identifier->name = name;
            return identifier;
        };
        Node* receiver = value(" receiver", type);
        std::vector<Node*> arguments;
        for (const Type* param : required.params) {
            arguments.push_back(value(" argument" + std::to_string(arguments.size()), param));
        }
        Node* send = nullptr;
        if (decl->messageKind == MessageKind::unary) {
            auto unary = arena.make<UnarySend>(at);
            unary->receiver = receiver;
            unary->selector = selector;
            unary->selectorRange = at;
            send = unary;
        }
        else if (decl->messageKind == MessageKind::binary) {
            auto binary = arena.make<BinarySend>(at);
            binary->receiver = receiver;
            binary->selector = selector;
            binary->selectorRange = at;
            binary->argument = arguments[0];
            send = binary;
        }
        else {
            auto keyword = arena.make<KeywordSend>(at);
            keyword->receiver = receiver;
            keyword->selector = selector;
            keyword->partRanges.push_back(at);
            keyword->arguments = arguments;
            send = keyword;
        }
        receiver->parent = send;
        for (Node* argument : arguments) {
            argument->parent = send;
        }
        const size_t errors = diagnostics_.errorCount();
        const Type* answer = check(send, nullptr);
        answer = diagnostics_.errorCount() == errors ? answer : types_.error();
        popScope();
        context_ = FunctionContext{};
        // Only asked: no send of the program's.
        for (ast::NodeId id = firstNode; id < arena.nextId(); ++id) {
            model_.sends.erase(id);
        }
        return answer;
    };
    const Type* result = ask(true);
    const bool understood = result != types_.error();

    const bool wantsResult = required.result != types_.voidType();
    if (understood && (!wantsResult || typeIdentity(result, model_) == typeIdentity(required.result, model_))) {
        return "";
    }
    auto spelled = [&](const std::vector<const Type*>& params, const Type* answer) {
        std::vector<std::string> names;
        for (const Type* param : params) {
            names.push_back(qualifiedTypeName(param, model_, false));
        }
        return "'" + joined(selector, names) + (answer != nullptr && answer != types_.voidType() ? " -> " + qualifiedTypeName(answer, model_, false) : "") + "'";
    };
    const std::string name = "'" + typeName(type) + "'";
    const std::string wanted = spelled(required.params, required.result);
    if (understood) {
        return wanted + ", and " + name + " answers " + (result == types_.voidType() ? "nothing" : "'" + typeName(result) + "'");
    }
    if (isBlank(type)) {
        return "'" + selector + "', and " + name + " may not have it; list it in 'requires " + type->name + " { … }' too";
    }
    const MessageInfo* found = known;
    if (found == nullptr && isBlankClass(type)) {
        const ClassInfo* const blank = canonical(type)->classInfo;
        return "'" + selector + "', and " + name + " may not have it; list it in 'requires " + blank->name + ": " + blank->superclass->name + " { … }' too";
    }
    if (found == nullptr && ask(false) != types_.error()) {
        // One of bob's own, such as `incr`: only a variable can take it.
        return "'" + selector + "', and the one " + name + " has changes its receiver, which 'requires' can't ask for";
    }
    if (found == nullptr && required.params.empty() && type->kind == TypeKind::record && type->record->isUnion && type->record->field(selector) != nullptr) {
        return "'" + selector + "', and " + name + " is a @[union], whose fields are only read in 'unsafe' code";
    }
    if (found == nullptr || found->isPrivate || !found->isInstance) {
        return "'" + selector + "', and " + name + " doesn't have it";
    }
    if (found->failureType != nullptr) {
        return "'" + selector + "', and the one " + name + " has can fail";
    }
    if (found->isAsync || found->isMutating) {
        return "'" + selector + "', and the one " + name + " has is @[" + (found->isAsync ? "async" : "mutating") + "]";
    }
    std::vector<const Type*> params;
    for (const LocalInfo* param : found->params) {
        params.push_back(param->type);
    }
    return wanted + ", and " + name + " has " + spelled(params, found->returnType);
}

}
