// Generic blocks (docs/bob-proposal-generics.md): `Vector of: int32` becomes a class of its own, made
// from a copy of the generic one's syntax tree. Its nodes have their own ids, so nothing after name
// lookup knows the class was ever generic.

#include "analyzerInternal.h"
#include "ast/astClone.h"
#include "layout.h"

#include <algorithm>

namespace bob::sema::detail {

void Analyzer::declareGeneric(const GenericDecl* decl)
{
    constexpr const char* later = "a later step of generics";
    for (const Attribute* attribute : decl->attributes) {
        misplacedAttribute(attribute, "the attribute '@[" + attribute->name + "]' on a generic block");
    }
    // `generic [T: type]`, without the block.
    const SourceRange header{decl->range.begin, decl->params.empty() ? decl->range.end : decl->params.back()->range.end + 1};
    std::vector<GenericClass*> classes;
    for (const Node* item : decl->items) {
        auto classDecl = nodeCast<ClassDecl>(item);
        if (classDecl == nullptr) {
            continue;
        }
        if (declaredHere(classDecl->name)) {
            error(classDecl->nameRange, "sema.redeclared", "'" + classDecl->name + "' is already declared");
            continue;
        }
        classes.push_back(&(generics_[classDecl->name] = GenericClass{decl, classDecl, false}));
    }
    if (!space_.empty()) {
        error(header, "sema.invalidNamespace", "a generic block belongs at unit level or in a module's section, not in a namespace");
        return;
    }
    if (exporting_) {
        unsupported(header, "a generic block in a module's interface", later);
        return;
    }
    bool reported = false;
    for (const Node* item : decl->items) {
        if (auto extends = nodeCast<ExtendsDecl>(item)) {
            unsupported({extends->range.begin, extends->target->range.end}, "'extends' in a generic block", later);
            reported = true;
        }
    }
    reported = !checkRequires(decl) || reported;
    for (GenericClass* generic : classes) {
        generic->isBuilt = !reported;
    }
}

void Analyzer::reportBareGeneric(const Node* name, const std::string& generic)
{
    const GenericClass& found = generics_.at(generic);
    if (!found.isBuilt) {
        return;
    }
    std::string blanks;
    for (const Node* node : found.block->params) {
        blanks += (blanks.empty() ? "" : ", ") + static_cast<const GenericParam*>(node)->name;
    }
    auto send = nodeCast<KeywordSend>(name->parent);
    if (send != nullptr && send->receiver == name && send->selector.rfind("of:", 0) == 0) {
        error(name, "sema.genericArguments",
              "'" + generic + " of: …' is a type, and an expression can't spell one out; give it a name, as in '@[alias] type Filled := " + generic + " of: …;', and use that");
        return;
    }
    error(name, "sema.genericArguments", "'" + generic + "' is generic, so say what fills in " + blanks + ": '" + generic + " of: …'");
}

void Analyzer::fillInGenerics(const std::vector<UnitItem>& items)
{
    if (generics_.empty()) {
        return;
    }
    exporting_ = false;
    resolveValueParams(items);
    if (isBlockCheck_) {
        copyBlocks(items);
    }
    else {
        checkBlocks();
    }
    for (const UnitItem& item : items) {
        if (item.node->kind != NodeKind::genericDecl) {
            LookupScope scope(*this, Origin{nullptr, false, item.space});
            fillInUses(item.node);
        }
    }
    // A copy's own uses may make more copies.
    for (size_t i = 0; i < model_.genericCopies.size(); ++i) {
        const GenericCopy* copy = model_.genericCopies[i].get();
        LookupScope scope(*this, copy->classInfo->origin);
        fillInUses(copy->classInfo->decl);
        for (const RequiresDecl* requirement : copy->requirements) {
            fillInUses(requirement);
        }
    }
}

void Analyzer::fillInUses(const Node* root)
{
    std::vector<const Node*> pending{root};
    while (!pending.empty()) {
        const Node* node = pending.back();
        pending.pop_back();
        auto message = nodeCast<TypeMessage>(node);
        auto receiver = message != nullptr ? nodeCast<TypeName>(message->receiver) : nullptr;
        const bool fillsIn = receiver != nullptr && message->selector == "of:" && generics_.count(receiver->name) != 0;
        if (fillsIn) {
            resolveType(message);
        }
        auto typeName = nodeCast<TypeName>(node);
        auto identifier = nodeCast<Identifier>(node);
        if (typeName != nullptr || identifier != nullptr) {
            if (const GenericClass* generic = sameBlock(typeName != nullptr ? typeName->name : identifier->name)) {
                copyClass(node, *generic, lookupCopy_->arguments);
            }
        }
        const std::vector<ChildRef> children = childrenOf(node);
        for (auto child = children.rbegin(); child != children.rend(); ++child) {
            if (!fillsIn || child->node != receiver) {
                pending.push_back(child->node);
            }
        }
    }
}

const Type* Analyzer::fillInGeneric(const TypeMessage* use)
{
    if (auto known = genericUses_.find(use->id); known != genericUses_.end()) {
        return known->second;
    }
    const GenericClass generic = generics_.at(static_cast<const TypeName*>(use->receiver)->name);
    std::vector<GenericArgument> arguments;
    const Type* type = types_.error();
    if (generic.isBuilt && genericArguments(use, generic, arguments)) {
        if (const GenericCopy* copy = copyClass(use, generic, arguments)) {
            type = copy->classInfo->type;
            if (isBlockCheck_ && (lookupCopy_ == nullptr || lookupCopy_->isOwn)) {
                usesToFit_.push_back({use, copy});
            }
        }
    }
    genericUses_[use->id] = type;
    return type;
}

// What `of:` gives each parameter, in the parameters' order. One parameter takes what follows
// whole, a tuple too; several take a list in order, or by name.
bool Analyzer::genericArguments(const TypeMessage* use, const GenericClass& generic, std::vector<GenericArgument>& arguments)
{
    const std::vector<Node*>& params = generic.block->params;
    auto paramName = [&](size_t i) -> const std::string& { return static_cast<const GenericParam*>(params[i])->name; };
    std::vector<const Node*> given(params.size(), nullptr);
    if (params.size() == 1) {
        given[0] = use->arguments[0];
    }
    else {
        std::string blanks;
        for (size_t i = 0; i < params.size(); ++i) {
            blanks += (i == 0 ? "" : ", ") + paramName(i);
        }
        const std::string takes = "'" + generic.decl->name + "' has " + std::to_string(params.size()) + " blanks to fill in (" + blanks + ")";
        auto list = nodeCast<TupleType>(use->arguments[0]);
        if (list == nullptr || list->elements.size() != params.size()) {
            error(use->arguments[0], "sema.genericArguments",
                  takes + ", and this gives " + std::to_string(list != nullptr ? list->elements.size() : 1) + "; write '" + generic.decl->name + " of: [" + blanks + "]'");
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
                      (type->pending ? "; write it in full, such as 'array of: int32' or '{ int32 -> bool }'" : ""));
            type = types_.error();
        }
        ok = ok && type != types_.error();
        argument.type = type;
    }
    return ok;
}

void Analyzer::resolveValueParams(const std::vector<UnitItem>& items)
{
    LookupScope scope(*this, Origin{});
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
            for (auto& generic : generics_) {
                generic.second.isBuilt = generic.second.isBuilt && generic.second.block != block;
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

const Analyzer::GenericClass* Analyzer::sameBlock(const std::string& name) const
{
    if (lookupCopy_ == nullptr) {
        return nullptr;
    }
    const auto found = generics_.find(name);
    return found != generics_.end() && found->second.block == lookupCopy_->block ? &found->second : nullptr;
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

const GenericCopy* Analyzer::knownCopy(const ClassDecl* pattern, const std::vector<GenericArgument>& arguments) const
{
    const auto found = copiesByTypes_.find({pattern, identities(arguments)});
    return found != copiesByTypes_.end() ? found->second : nullptr;
}

const GenericCopy* Analyzer::copyClass(const Node* use, const GenericClass& generic, const std::vector<GenericArgument>& arguments, CopyFor purpose)
{
    constexpr int maxDepth = 50;
    constexpr size_t maxCopies = 1000;
    if (const GenericCopy* known = knownCopy(generic.decl, arguments)) {
        return known;
    }
    if (tooManyCopies_) {
        return nullptr;
    }
    // `Vector of: int32`, `Pair of: [string, n.Date]`: what a program would write for it at the unit's top level.
    std::string name = generic.decl->name + " of: ";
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
    for (int n = 2; copyNames_.count(name) != 0 && !isBlockCheck_; ++n) {
        name = written + " #" + std::to_string(n);
    }

    const int depth = lookupCopy_ == nullptr ? 1 : lookupCopy_->depth + 1;
    if (depth > maxDepth || model_.genericCopies.size() >= maxCopies) {
        reportTooManyCopies(use, generic, name);
        return nullptr;
    }
    auto owned = std::make_unique<GenericCopy>();
    GenericCopy* copy = owned.get();
    copy->block = generic.block;
    copy->pattern = generic.decl;
    copy->number = static_cast<uint32_t>(model_.genericCopies.size() + 1);
    copy->use = use;
    copy->neededBy = lookupCopy_;
    copy->depth = depth;
    copy->isOwn = purpose != CopyFor::use;
    copy->arguments = arguments;
    for (size_t i = 0; i < arguments.size(); ++i) {
        addBlank(copy, static_cast<const GenericParam*>(generic.block->params[i]), copy->arguments[i]);
    }
    model_.genericCopies.push_back(std::move(owned));
    // The classes of a block share its blanks, so one of them reads what these need.
    if (isBlockCheck_ && purpose != CopyFor::block) {
        copyRequirements(copy);
    }
    copiesByTypes_[{generic.decl, identities(arguments)}] = copy;
    copyNames_.insert(name);
    auto decl = static_cast<ClassDecl*>(cloneTree(model_.copiedNodes, generic.decl, copy->number));
    decl->name = name;

    const bool exporting = exporting_;
    exporting_ = false;
    {
        LookupScope scope(*this, Origin{nullptr, false, "", copy});
        declareClass(decl);
    }
    exporting_ = exporting;
    copy->classInfo = model_.classes.back().get();
    return copy;
}

const Node* Analyzer::unitUse(const Node* use) const
{
    for (const GenericCopy* copy = lookupCopy_; copy != nullptr; copy = copy->neededBy) {
        use = copy->use;
    }
    return use;
}

void Analyzer::reportTooManyCopies(const Node* use, const GenericClass& generic, const std::string& name)
{
    tooManyCopies_ = true;
    // Said in full, so it goes straight to where the unit asks for the first of them.
    const SourceRange at = unitUse(use)->range;
    // The first of them say best what repeats.
    std::vector<const GenericCopy*> chain;
    for (const GenericCopy* copy = lookupCopy_; copy != nullptr; copy = copy->neededBy) {
        if (copy->pattern == generic.decl) {
            chain.push_back(copy);
        }
    }
    if (chain.size() < 2) {
        diagnostics_.error(at, "sema.genericTooDeep", "filling in this unit's generic classes makes too many classes; '" + name + "' is one more than it may");
        return;
    }
    diagnostics_.error(at, "sema.genericTooDeep",
          "'" + generic.decl->name + "' never stops needing more classes: '" + chain.back()->classInfo->name + "' needs '" + chain[chain.size() - 2]->classInfo->name +
              "', and so on; use '" + generic.decl->name + "' with the same blanks inside itself");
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
        each.range.copy = 0;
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
        std::string message = "'" + asked->classInfo->name + "' can't be made: ";
        if (asked != copy) {
            const std::string& needed = copy->classInfo->name;
            message += "it needs " + (needed.size() > 200 ? "another '" + copy->pattern->name + "'" : "'" + needed + "'") + ", and there ";
        }
        Diagnostic atUse{Severity::error, asked->use->range, each.code, message + each.message, {}};
        result.push_back(std::move(atUse));
        result.push_back({Severity::note, each.range, each.code, "the problem is here in '" + copy->pattern->name + "'", {}});
    }
    diagnostics.replace(std::move(result));
}

}
