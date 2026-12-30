// `extends array of: T { … }` in a generic block (docs/bob-proposal-generics.md §3.4). What fills in the
// blanks is only known where a message is sent, so that's when a copy is made: the receiver's type is
// matched with the `extends` block's, the arguments' types with the message's parameters if that leaves
// blanks (`map:`), and the copy is declared as an ordinary extension of that type.

#include "analyzerInternal.h"
#include "ast/astClone.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

// The arguments that are types, of a built-in type that can be written with a blank in it; empty for others.
std::vector<const Node*> containedTypes(const TypeMessage* type)
{
    auto name = nodeCast<TypeName>(type->receiver);
    const std::string container = name != nullptr ? name->name + " " + type->selector : "";
    if (container == "array of:" || container == "dictionary of:" || container == "set of:" || container == "slice of:" || container == "pointer to:" ||
        container == "volatilePointer to:" || container == "array of:by:") {
        return {type->arguments[0]};
    }
    if (container == "hashtable keys:values:") {
        return {type->arguments[0], type->arguments[1]};
    }
    return {};
}

bool canBeExtended(const TypeMessage* type)
{
    auto name = nodeCast<TypeName>(type->receiver);
    return !containedTypes(type).empty() && type->selector != "of:by:" &&
           (name->name == "array" || name->name == "dictionary" || name->name == "set" || name->name == "hashtable");
}

const GenericParam* paramNamed(const GenericDecl* block, const Node* node)
{
    auto name = nodeCast<TypeName>(node);
    for (const Node* param : name != nullptr ? block->params : std::vector<Node*>{}) {
        if (static_cast<const GenericParam*>(param)->name == name->name) {
            return static_cast<const GenericParam*>(param);
        }
    }
    return nullptr;
}

bool namesParam(const GenericDecl* block, const Node* node)
{
    if (paramNamed(block, node) != nullptr) {
        return true;
    }
    const ChildList children = childrenOf(node);
    return std::any_of(children.begin(), children.end(), [&](const ChildRef& child) { return namesParam(block, child.node); });
}

// A generic block that's wrong, which has been reported there.
const GenericCopy brokenBlock;

}

void Analyzer::declareGenericExtension(const GenericDecl* block, const ExtendsDecl* decl)
{
    genericExtensions_.push_back(std::make_unique<GenericExtension>());
    GenericExtension& extension = *genericExtensions_.back();
    extension.block = block;
    extension.decl = decl;
    extension.origin = currentOrigin();
    extension.settings = unitSettings();
    for (const Node* member : decl->members) {
        if (auto message = nodeCast<MessageDecl>(member)) {
            std::vector<const GenericExtension*>& known = extensionsBySelector_[message->selector];
            if (known.empty() || known.back() != &extension) {
                known.push_back(&extension);
            }
        }
    }
}

// The generic type `name` is in the block's code: one of its own, or what the name means there.
const Analyzer::GenericType* Analyzer::genericIn(const std::string& name, const GenericItem& item)
{
    for (const auto& generic : generics_) {
        if (generic->block == item.block && generic->name == name) {
            return generic.get();
        }
    }
    LookupScope scope(*this, item.origin);
    return lookupName(name).generic;
}

// ---------------------------------------------------------------------------
// The declaration

void Analyzer::findFilledBlanks(const Node* target, const GenericItem& item, std::set<std::string>& found)
{
    if (const GenericParam* param = paramNamed(item.block, target)) {
        found.insert(param->name);
        return;
    }
    if (auto name = nodeCast<TypeName>(target)) {
        const GenericType* generic = genericIn(name->name, item);
        if (generic != nullptr && generic->block == item.block) {
            for (const Node* param : item.block->params) {
                found.insert(static_cast<const GenericParam*>(param)->name);
            }
        }
        return;
    }
    std::vector<const Node*> parts;
    if (auto message = nodeCast<TypeMessage>(target)) {
        parts = containedTypes(message);
        if (!parts.empty() && message->selector == "of:by:") {
            parts.push_back(message->arguments[1]);
        }
        auto name = nodeCast<TypeName>(message->receiver);
        if (parts.empty() && name != nullptr && message->selector == "of:" && genericIn(name->name, item) != nullptr) {
            parts.push_back(message->arguments[0]);
        }
    }
    else if (target->kind == NodeKind::optionalType || target->kind == NodeKind::tupleType || target->kind == NodeKind::tupleTypeElement ||
             (target->kind == NodeKind::blockType && !static_cast<const BlockType*>(target)->cFunction)) {
        for (const ChildRef& child : childrenOf(target)) {
            parts.push_back(child.node);
        }
    }
    for (const Node* part : parts) {
        findFilledBlanks(part, item, found);
    }
}

// Every blank has to be clear from the type that's extended (§3.4 rules 1 and 3).
bool Analyzer::checkExtensionTarget(const GenericExtension& extension)
{
    const Node* target = extension.decl->target;
    auto message = nodeCast<TypeMessage>(target);
    auto name = nodeCast<TypeName>(message != nullptr ? message->receiver : target);
    const GenericType* generic = name != nullptr ? genericIn(name->name, extension) : nullptr;
    const bool isGeneric = generic != nullptr && (message != nullptr ? message->selector == "of:" : generic->block == extension.block);
    if (const GenericParam* param = paramNamed(extension.block, target)) {
        error(target, "sema.cannotExtend", "'" + param->name + "' can be any type, and an extension is for one kind of type, such as 'array of: " + param->name + "'");
        return false;
    }
    if (!isGeneric && (message == nullptr || !canBeExtended(message))) {
        error(target, "sema.cannotExtend",
              "an 'extends' in a generic block is for a container ('array of: T', 'dictionary of: T', 'hashtable keys: string values: T') or a generic class, record or enum "
              "filled in with its blanks; one for another type goes outside the block");
        return false;
    }
    std::set<std::string> found;
    findFilledBlanks(target, extension, found);
    for (const Node* node : extension.block->params) {
        auto param = static_cast<const GenericParam*>(node);
        if (found.count(param->name) != 0) {
            continue;
        }
        const std::string blank = "'" + param->name + "'";
        for (const Node* member : extension.decl->members) {
            auto each = nodeCast<MessageDecl>(member);
            std::set<std::string> inParams;
            for (const Node* taken : each != nullptr ? each->params : std::vector<Node*>{}) {
                findFilledBlanks(static_cast<const MessageParam*>(taken)->type, extension, inParams);
            }
            if (each != nullptr && inParams.count(param->name) == 0) {
                error(each->selectorRange, "sema.genericArguments",
                      "nothing can fill in " + blank + " when '" + each->selector + "' is sent: it has to be in the type that's extended or in one of the message's parameters; "
                          "a message without it goes in a block without " + blank);
                return false;
            }
        }
    }
    return true;
}

// Two that could both give a type the same message.
void Analyzer::checkExtensionClashes()
{
    for (const auto& [selector, extensions] : extensionsBySelector_) {
        for (size_t i = 1; i < extensions.size(); ++i) {
            const GenericExtension& later = *extensions[i];
            for (size_t j = 0; j < i && later.own != nullptr && later.own->extended != nullptr; ++j) {
                const GenericExtension& earlier = *extensions[j];
                std::vector<GenericArgument> ignored;
                const bool clashes = extendedType(earlier, later.own->extended, ignored) != nullptr ||
                                     (earlier.own != nullptr && earlier.own->extended != nullptr && extendedType(later, earlier.own->extended, ignored) != nullptr);
                if (!clashes) {
                    continue;
                }
                for (const Node* member : later.decl->members) {
                    auto message = nodeCast<MessageDecl>(member);
                    if (message != nullptr && message->selector == selector) {
                        LookupScope scope(*this, Origin{nullptr, false, "", later.own});
                        if (model_.core != nullptr && earlier.origin.module == &model_.core->containers) {
                            error(message->selectorRange, "sema.extensionClash",
                                  "'" + typeName(later.own->extended) + "' already understands '" + selector + "'; an extension adds new messages and can't replace one");
                            break;
                        }
                        error(message->selectorRange, "sema.redeclared",
                              "'" + typeName(later.own->extended) + "' already has '" + selector + "' from another generic block" +
                                  (earlier.origin.module != nullptr ? " in module '" + earlier.origin.module->name + "'" : ""));
                        break;
                    }
                }
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Working out the blanks

bool Analyzer::bindBlank(const GenericParam* param, GenericArgument value, const GenericItem& item, std::vector<GenericArgument>& arguments)
{
    if ((param->valueType != nullptr) != value.isValue) {
        return false;
    }
    if (value.isValue) {
        const auto type = valueParams_.find(param);
        if (type == valueParams_.end()) {
            return false;
        }
        const Type* wanted = canonical(type->second);
        const Type* given = canonical(value.type);
        const bool isWhole = isInteger(wanted) || (isSubrange(wanted) && isInteger(wanted->inner));
        const bool isGivenWhole = isInteger(given) || (isSubrange(given) && isInteger(given->inner));
        const uint64_t magnitude = value.value < 0 ? static_cast<uint64_t>(-(value.value + 1)) + 1 : static_cast<uint64_t>(value.value);
        if (isWhole != isGivenWhole || (!isWhole && wanted != given) || (isWhole && value.isKnown && !integerFits(magnitude, value.value < 0, wanted))) {
            return false;
        }
        value.type = type->second;
    }
    const std::vector<Node*>& params = item.block->params;
    GenericArgument& bound = arguments[static_cast<size_t>(std::find(params.begin(), params.end(), param) - params.begin())];
    if (bound.type != nullptr) {
        return identities({bound}) == identities({value});
    }
    bound = std::move(value);
    return true;
}

bool Analyzer::matchTarget(const Node* target, const Type* type, const GenericItem& item, std::vector<GenericArgument>& arguments)
{
    const Type* plain = canonical(type);
    if (plain == nullptr || plain == types_.error() || plain->pending) {
        return false;
    }
    if (const GenericParam* param = paramNamed(item.block, target)) {
        GenericArgument value;
        value.type = type->resolved != nullptr ? plain : type;
        return bindBlank(param, std::move(value), item, arguments);
    }
    if (auto optional = nodeCast<OptionalType>(target)) {
        return plain->kind == TypeKind::optional && matchTarget(optional->inner, plain->inner, item, arguments);
    }
    if (auto tuple = nodeCast<TupleType>(target)) {
        if (!isTuple(plain) || plain->record->fields.size() != tuple->elements.size()) {
            return false;
        }
        for (size_t i = 0; i < tuple->elements.size(); ++i) {
            if (!matchTarget(static_cast<const TupleTypeElement*>(tuple->elements[i])->type, plain->record->fields[i].type, item, arguments)) {
                return false;
            }
        }
        return true;
    }
    if (auto block = nodeCast<BlockType>(target)) {
        if (!isBlock(plain) || plain->params.size() != block->params.size()) {
            return false;
        }
        for (size_t i = 0; i < block->params.size(); ++i) {
            if (!matchTarget(block->params[i], plain->params[i], item, arguments)) {
                return false;
            }
        }
        return block->result == nullptr || matchTarget(block->result, plain->result, item, arguments);
    }
    auto message = nodeCast<TypeMessage>(target);
    auto name = nodeCast<TypeName>(message != nullptr ? message->receiver : target);
    const std::vector<const Node*> contained = message != nullptr ? containedTypes(message) : std::vector<const Node*>{};
    if (!contained.empty()) {
        const TypeKind kind = name->name == "array"        ? (message->selector == "of:" ? TypeKind::array : TypeKind::fixedArray)
                              : name->name == "dictionary" ? TypeKind::dictionary
                              : name->name == "hashtable"  ? TypeKind::hashtable
                              : name->name == "set"        ? TypeKind::set
                              : name->name == "slice"      ? TypeKind::slice
                                                           : TypeKind::pointer;
        if (plain->kind != kind) {
            return false;
        }
        // Another index type is told apart once the copy is made.
        if (kind == TypeKind::fixedArray && paramNamed(item.block, message->arguments[1]) != nullptr && !matchTarget(message->arguments[1], plain->key, item, arguments)) {
            return false;
        }
        return contained.size() == 1 ? matchTarget(contained[0], plain->inner, item, arguments)
                                     : matchTarget(contained[0], plain->key, item, arguments) && matchTarget(contained[1], plain->inner, item, arguments);
    }
    const GenericType* generic = name != nullptr ? genericIn(name->name, item) : nullptr;
    if (generic != nullptr && (message == nullptr ? generic->block == item.block : message->selector == "of:")) {
        const GenericCopy* copy = copyOf(plain);
        if (copy == nullptr || copy->pattern != generic->decl) {
            return false;
        }
        const std::vector<Node*>& params = generic->block->params;
        std::vector<const Node*> given;
        if (message != nullptr && !givenArguments(message, *generic, given)) {
            return false;
        }
        for (size_t i = 0; i < params.size(); ++i) {
            const GenericParam* param = message == nullptr ? static_cast<const GenericParam*>(params[i]) : paramNamed(item.block, given[i]);
            const bool ok = param != nullptr               ? bindBlank(param, copy->arguments[i], item, arguments)
                            : copy->arguments[i].isValue ? true   // compared once the copy is made
                                                           : matchTarget(given[i], copy->arguments[i].type, item, arguments);
            if (!ok) {
                return false;
            }
        }
        return true;
    }
    if (namesParam(item.block, target)) {
        return true;   // the same
    }
    LookupScope scope(*this, item.origin);
    return typeIdentity(canonical(resolveType(target)), model_) == typeIdentity(plain, model_);
}

const Type* Analyzer::extendedType(const GenericExtension& extension, const Type* type, std::vector<GenericArgument>& arguments)
{
    const bool wasMuted = diagnostics_.isMuted();
    const Type* found = nullptr;
    for (const Type* candidate = canonical(type); candidate != nullptr && found == nullptr;) {
        arguments.assign(extension.block->params.size(), GenericArgument{});
        diagnostics_.mute(true);   // what's wrong with the target is reported where it's declared
        const bool matches = matchTarget(extension.decl->target, candidate, extension, arguments);
        diagnostics_.mute(wasMuted);
        if (!wasMuted) {
            diagnostics_.forgetMuted();
        }
        found = matches ? candidate : nullptr;
        const ClassInfo* above = isClass(candidate) ? candidate->classInfo->superclass : nullptr;
        candidate = above != nullptr ? above->type : nullptr;
    }
    return found;
}

// ---------------------------------------------------------------------------
// The copies

Analyzer::FilledExtension Analyzer::fillInExtensions(const Type* type, const std::string& selector, const Node* use, SendArguments* given)
{
    FilledExtension result;
    const auto named = extensionsBySelector_.find(selector);
    if (named == extensionsBySelector_.end()) {
        return result;
    }
    type = canonical(type);
    const bool isClassSide = type->kind == TypeKind::meta && type->instance != nullptr;
    if (isClassSide) {
        type = canonical(type->instance);
    }
    for (const GenericExtension* extension : named->second) {
        const bool isFromArguments = extension->inTarget.size() < extension->block->params.size();
        if (isFromArguments && given == nullptr) {
            continue;
        }
        std::vector<GenericArgument> arguments;
        const Type* extended = extendedType(*extension, type, arguments);
        if (extended == nullptr) {
            continue;
        }
        if (!extension->isBuilt && result.message != nullptr) {
            continue;   // what's wrong with that one is said at its block
        }
        const GenericCopy* copy = nullptr;
        if (extension->isBuilt && result.message == nullptr) {
            if (isFromArguments && !inferBlanks(*extension, selector, use, *given, arguments)) {
                result.unfit = &brokenBlock;   // said, and the arguments are checked
                return result;
            }
            copy = copyExtension(use, *extension, arguments, extended, selector, CopyFor::use);
        }
        else if (result.message != nullptr) {
            if (given->nodes != nullptr) {
                error(given->at, "sema.redeclared", "'" + typeName(type) + "' has '" + selector + "' from two extensions, and nothing says which is meant");
            }
            return result;
        }
        if (copy == nullptr || !copy->unfit.empty()) {
            result.unfit = copy != nullptr ? copy : &brokenBlock;
        }
        else if (isFromArguments && copy->added != nullptr) {
            const auto& messages = isClassSide ? copy->added->classMethods : copy->added->methods;
            const auto found = messages.find(selector);
            result.message = found != messages.end() ? found->second : nullptr;
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Blanks from arguments

const BlockLiteral* Analyzer::blockLiteralIn(const Node* node)
{
    auto send = nodeCast<KeywordSend>(node);
    return nodeCast<BlockLiteral>(send != nullptr && send->selector == "context:" ? send->receiver : node);
}

std::string Analyzer::patternText(const Node* pattern, const GenericItem& item) const
{
    const SourceFile* file = item.origin.module != nullptr ? item.origin.module->file.get() : options_.source;
    return file == nullptr ? "" : std::string(file->text().substr(pattern->range.begin, pattern->range.end - pattern->range.begin));
}

bool Analyzer::isFilledIn(const Node* pattern, const GenericItem& item, const std::vector<GenericArgument>& arguments)
{
    std::set<std::string> blanks;
    findFilledBlanks(pattern, item, blanks);
    for (size_t i = 0; i < arguments.size(); ++i) {
        if (arguments[i].type == nullptr && blanks.count(static_cast<const GenericParam*>(item.block->params[i])->name) != 0) {
            return false;
        }
    }
    return true;
}

const Type* Analyzer::typeWith(const Node* pattern, const GenericItem& item, const std::vector<GenericArgument>& arguments, const Node* use)
{
    partCopies_.push_back(std::make_unique<GenericCopy>());
    GenericCopy* copy = partCopies_.back().get();
    copy->block = item.block;
    copy->home = item.origin.module;
    copy->settings = item.settings;
    copy->use = use;
    copy->neededBy = lookupCopy_;
    copy->depth = lookupCopy_ != nullptr ? lookupCopy_->depth : 0;
    copy->arguments = arguments;
    for (size_t i = 0; i < arguments.size(); ++i) {
        if (arguments[i].type != nullptr) {
            addBlank(copy, static_cast<const GenericParam*>(item.block->params[i]), copy->arguments[i]);
        }
    }
    const Node* written = cloneTree(model_.copiedNodes, pattern);
    CheckingApart apart(*this);
    LookupScope scope(*this, Origin{nullptr, false, "", copy});
    // What's wrong with it is said when the message is declared.
    const bool wasMuted = diagnostics_.isMuted();
    diagnostics_.mute(true);
    fillInUses(written);
    diagnostics_.mute(wasMuted);
    finishLateClasses();
    diagnostics_.mute(true);
    const Type* type = resolveType(written);
    diagnostics_.mute(wasMuted);
    if (!wasMuted) {
        diagnostics_.forgetMuted();
    }
    return type;
}

// What's passed may be an object of a class below the one named, or one that implements the protocol.
bool Analyzer::matchArgument(const Node* pattern, const Type* type, const GenericItem& item, std::vector<GenericArgument>& arguments)
{
    std::vector<const Type*> candidates{type};
    const Type* plain = canonical(type);
    if (isClass(plain)) {
        for (const ClassInfo* above = plain->classInfo->superclass; above != nullptr; above = above->superclass) {
            candidates.push_back(above->type);
        }
        for (const ClassInfo* protocol : plain->classInfo->conformedProtocols()) {
            candidates.push_back(protocol->type);
        }
    }
    auto optional = nodeCast<OptionalType>(pattern);
    const Node* wanted = optional != nullptr && !isOptional(plain) ? optional->inner : pattern;
    for (const Type* candidate : candidates) {
        std::vector<GenericArgument> tried = arguments;
        if (matchTarget(wanted, candidate, item, tried)) {
            arguments = std::move(tried);
            return true;
        }
    }
    return false;
}

bool Analyzer::inferBlanks(const GenericExtension& extension, const std::string& selector, const Node* use, SendArguments& given, std::vector<GenericArgument>& arguments)
{
    const MessageDecl* decl = nullptr;
    for (const Node* member : extension.decl->members) {
        auto message = nodeCast<MessageDecl>(member);
        decl = message != nullptr && message->selector == selector ? message : decl;
    }
    const std::vector<Node*>* nodes = given.nodes;
    const size_t count = std::min(decl->params.size(), given.types.size());
    auto patternOf = [&](size_t i) { return static_cast<const MessageParam*>(decl->params[i])->type; };
    // What says most by itself first: a value, then a block once it's known what it takes, then a literal, which adapts,
    // and last what says nothing.
    auto rankOf = [&](size_t i) {
        const Node* node = nodes != nullptr ? (*nodes)[i] : nullptr;
        const BlockLiteral* literal = node != nullptr ? blockLiteralIn(node) : nullptr;
        if (literal != nullptr) {
            auto block = nodeCast<BlockType>(patternOf(i));
            const bool isKnown = block == nullptr || std::all_of(block->params.begin(), block->params.end(), [&](const Node* param) { return isFilledIn(param, extension, arguments); });
            return isKnown ? 1 : 3;
        }
        auto list = node != nullptr ? nodeCast<ArrayLiteral>(node) : nullptr;
        if (node != nullptr && (node->kind == NodeKind::nilLiteral || (list != nullptr && list->elements.empty()))) {
            return 4;
        }
        return node != nullptr && isUntypedLiteral(node) ? 2 : 0;
    };
    auto unfilled = [&]() {
        const auto found = std::find_if(arguments.begin(), arguments.end(), [](const GenericArgument& each) { return each.type == nullptr; });
        return found == arguments.end() ? std::string() : static_cast<const GenericParam*>(extension.block->params[static_cast<size_t>(found - arguments.begin())])->name;
    };
    std::vector<bool> isDone(count, false);
    while (!unfilled().empty()) {
        size_t next = count;
        for (size_t i = 0; i < count; ++i) {
            if (!isDone[i] && !isFilledIn(patternOf(i), extension, arguments) && (next == count || rankOf(i) < rankOf(next))) {
                next = i;
            }
        }
        if (next == count) {
            return false;
        }
        isDone[next] = true;
        const Node* pattern = patternOf(next);
        auto block = nodeCast<BlockType>(pattern);
        const std::string written = patternText(pattern, extension);
        if (nodes != nullptr) {
            const Node* node = (*nodes)[next];
            const Type* expected = nullptr;
            if (block != nullptr && blockLiteralIn(node) != nullptr) {
                Type* shape = types_.pendingBlock();
                shape->name = written.empty() ? shape->name : written;
                shape->arityKnown = true;
                for (const Node* param : block->params) {
                    const Type* type = isFilledIn(param, extension, arguments) ? typeWith(param, extension, arguments, use) : nullptr;
                    shape->params.push_back(type);
                }
                // Left out when that's what is asked.
                if (block->result == nullptr) {
                    shape->result = types_.voidType();
                }
                else if (isFilledIn(block->result, extension, arguments)) {
                    shape->result = typeWith(block->result, extension, arguments, use);
                }
                expected = shape;
            }
            const Type* const saved = blockShape_;
            blockShape_ = expected;
            const size_t errors = diagnostics_.errorCount();
            given.types[next] = check(node, expected);
            blockShape_ = saved;
            if (expected != nullptr && diagnostics_.errorCount() != errors) {
                return false;   // its own errors say enough
            }
        }
        const Type* type = given.types[next];
        if (type == types_.error()) {
            return false;
        }
        const std::string blank = unfilled();
        const bool givesNothing = block != nullptr && block->result != nullptr && isBlock(canonical(type)) && canonical(type)->result == types_.voidType();
        const bool matches = !givesNothing && matchArgument(pattern, type, extension, arguments) &&
                             std::all_of(arguments.begin(), arguments.end(), [&](const GenericArgument& each) {
                                 return each.type == nullptr || (isValueType(each.type) && !each.type->pending && each.type->kind != TypeKind::blockToInfer &&
                                                                 each.type->kind != TypeKind::reflector);
                             });
        if (matches) {
            continue;
        }
        if (nodes != nullptr) {
            error((*nodes)[next], "sema.genericArguments",
                  "this doesn't say what fills in '" + blank + "' of '" + selector + "': " +
                      (givesNothing ? "the block has to give a value" + (written.empty() ? "" : ", as '" + written + "' says")
                                    : (written.empty() ? "" : "it takes '" + written + "' here, and ") + "this is '" + typeName(type) + "'"));
        }
        return false;
    }
    return true;
}

const GenericCopy* Analyzer::copyExtension(const Node* use, const GenericExtension& extension, const std::vector<GenericArgument>& arguments,
                                           const Type* extended, const std::string& selector, CopyFor purpose)
{
    if (const GenericCopy* known = knownCopy(extension.decl, arguments)) {
        return known;
    }
    if (tooManyCopies_) {
        return nullptr;
    }
    GenericCopy* copy = newCopy(use, extension, extension.decl, arguments, selector, purpose);
    if (copy == nullptr) {
        return nullptr;
    }
    copy->extension = extension.decl;
    copy->extended = extended;
    copy->selector = selector;
    copy->isFromArguments = extension.inTarget.size() < extension.block->params.size();
    auto decl = static_cast<ExtendsDecl*>(cloneTree(model_.copiedNodes, extension.decl, copy->number));
    copy->tree = decl;
    const Origin origin{nullptr, false, "", copy};
    if (purpose != CopyFor::use) {
        // The block's own: declared with the unit's extensions.
        pendingExtensions_.push_back({decl, nullptr, false, "", copy});
        return copy;
    }
    CheckingApart apart(*this);
    LookupScope scope(*this, origin);
    for (const RequiresDecl* requirement : copy->requirements) {
        fillInUses(requirement);
    }
    finishLateClasses();
    copy->unfit = whyUnfit(copy);
    if (!copy->unfit.empty()) {
        return copy;
    }
    fillInUses(decl);
    finishLateClasses();
    // A value worked out from a blank (`size + 1`) can still be another.
    if (typeIdentity(canonical(resolveType(decl->target)), model_) != typeIdentity(extended, model_)) {
        copy->unfit = "'" + selector + "' isn't for '" + typeName(extended) + "'";
        return copy;
    }
    declareExtension(decl);
    return copy;
}

void Analyzer::finishLateClasses()
{
    fillInCopies();
    std::vector<const GenericCopy*> copies;
    bool hasValues = false;
    for (; finishedCopies_ < model_.genericCopies.size(); ++finishedCopies_) {
        const GenericCopy* copy = model_.genericCopies[finishedCopies_].get();
        shareCopy(copy);
        hasValues = hasValues || copy->record != nullptr || copy->enumInfo != nullptr;
        if (copy->enumInfo != nullptr) {
            resolveEnum(copy->enumInfo);
        }
        if (copy->record != nullptr) {
            resolveRecord(copy->record);
        }
        if (copy->classInfo != nullptr) {
            copies.push_back(copy);
            lateClasses_.insert(copy->classInfo);
        }
    }
    if (hasValues) {
        checkValueTypes(true);
    }
    for (const GenericCopy* copy : copies) {
        resolveClass(copy->classInfo);
    }
    std::vector<ClassInfo*> ordered;   // a class after the one it inherits
    std::unordered_set<const ClassInfo*> isOrdered;
    for (const GenericCopy* copy : copies) {
        std::vector<ClassInfo*> chain;
        for (ClassInfo* each = copy->classInfo; each != nullptr && lateClasses_.count(each) != 0 && isOrdered.insert(each).second; each = each->superclass) {
            chain.push_back(each);
        }
        ordered.insert(ordered.end(), chain.rbegin(), chain.rend());
    }
    for (ClassInfo* info : ordered) {
        // Sends to the class above may already be direct calls that would miss this one's messages.
        if (info->superclass != nullptr && lateClasses_.count(info->superclass) == 0) {
            LookupScope scope(*this, info->origin);
            error(info->decl->superclass, "sema.unsupported",
                  "it inherits '" + info->superclass->name + "', which the program already uses, and is first needed inside an 'extends', which is too late; "
                      "name it in the program too, as in '@[alias] type Name := " + info->name + ";'");
        }
        declareClassMembers(info, info->decl->members);
    }
    for (ClassInfo* info : ordered) {
        addOverriddenAccessors(info);
    }
    for (ClassInfo* info : ordered) {
        completeClass(info);
    }
    for (ClassInfo* info : ordered) {
        resolveDefaultable(info);
    }
    for (ClassInfo* info : ordered) {
        CheckingApart apart(*this);
        checkFieldInitializers(info);
    }
}

}
