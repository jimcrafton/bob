#include "analyzerInternal.h"
#include "layout.h"
#include "lint/lint.h"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <utility>

namespace bob::sema::detail {

namespace {

std::string conversionMessage(const std::string& number)
{
    return number.rfind("uint", 0) == 0 ? "asUInt" + number.substr(4) : "as" + std::string(1, static_cast<char>(number[0] - 'a' + 'A')) + number.substr(1);
}

// The expression that makes `n`, a `from`, a `to`.
std::string conversionOf(const Type* from, const Type* to)
{
    if (to->distinctOf != nullptr) {
        const Type* base = canonical(to->distinctOf);
        const std::string number = canWiden(from, base) ? "n" : conversionOf(from, base);
        return to->name + " fromValue: " + (base->distinctOf != nullptr && number != "n" ? "(" + number + ")" : number);
    }
    return "n " + (from->distinctOf != nullptr && canonical(from->distinctOf) == to ? "value" : conversionMessage(to->name));
}

}

std::string conversionHint(const Type* from, const Type* to)
{
    from = canonical(from);
    to = canonical(to);
    const std::string expression = conversionOf(from, to);
    return "'" + (to->distinctOf != nullptr ? expression : expression.substr(2)) + "'";
}

bool isArithmeticOperator(std::string_view op)
{
    return op == "+" || op == "-" || op == "*" || op == "/" || op == "%";
}

bool isBitwiseOperator(std::string_view op)
{
    return op == "and" || op == "or" || op == "xor";
}

bool isComparisonOperator(std::string_view op)
{
    return op == "=" || op == "<>" || op == "<" || op == "<=" || op == ">" || op == ">=";
}

std::string stringAttribute(const Node* node, std::string_view name)
{
    for (const Attribute* attribute : node->attributes) {
        if (attribute->name == name) {
            auto value = nodeCast<StringLiteral>(attribute->value);
            return value != nullptr ? value->value : "";
        }
    }
    return "";
}

bool hasAttribute(const Node* node, std::string_view name)
{
    for (const Attribute* attribute : node->attributes) {
        if (attribute->name == name) {
            return true;
        }
    }
    return false;
}

int valueSelectorArity(const std::string& selector)
{
    if (selector == "value") {
        return 0;
    }
    if (selector.empty() || selector.size() % 6 != 0) {
        return -1;
    }
    for (size_t i = 0; i < selector.size(); i += 6) {
        if (selector.compare(i, 6, "value:") != 0) {
            return -1;
        }
    }
    return static_cast<int>(selector.size() / 6);
}

std::string labelSelector(const std::vector<std::string>& labels)
{
    std::string selector;
    for (const std::string& label : labels) {
        selector += label + ":";
    }
    return selector;
}

std::vector<std::string> selectorParts(const std::string& selector)
{
    std::vector<std::string> parts;
    for (size_t start = 0; start < selector.size();) {
        size_t colon = selector.find(':', start);
        if (colon == std::string::npos) {
            parts.push_back(selector.substr(start));
            break;
        }
        size_t end = colon + 1 < selector.size() && selector[colon + 1] == '=' ? colon + 2 : colon + 1;
        parts.push_back(selector.substr(start, end - start));
        start = end;
    }
    return parts;
}

bool isSetterSelector(const std::string& selector)
{
    return selector.size() > 2 && selector.compare(selector.size() - 2, 2, ":=") == 0;
}

std::string setterField(const std::string& selector)
{
    return selector.substr(0, selector.size() - 2);
}

// ---------------------------------------------------------------------------
// declarations

void Analyzer::run(const Unit* unit)
{
    unit_ = unit;
    muteOutsideBlocks();
    model_.program.name = unit->unitKind == UnitKind::fragment ? "" : unit->name;
    model_.program.type = types_.addProgram(&model_.program);
    model_.freestanding = options_.freestanding;
    model_.errorTraces = options_.errorTraces;
    model_.platform.name = "Platform";
    unitOverflow_ = overflowFrom(unit, OverflowMode::trap, {"overflow", "reflect", "contracts", "links", "noalloc"});
    bool contracts = true;
    contractsSetting(unit, contracts);
    for (const Attribute* attribute : unit->attributes) {
        if (attribute->name == "reflect") {
            reflectAttribute(attribute, unitReflect_);
        }
        else if (attribute->name == "noalloc") {
            if (attribute->value != nullptr) {
                error(attribute, "sema.invalidAttribute", "'@[noalloc]' takes no value");
            }
            unitNoalloc_ = true;
        }
        else if (attribute->name == "links") {
            linksAttribute(attribute, model_.links);
        }
    }
    const auto coreStarted = std::chrono::steady_clock::now();
    loadCore(unit);
    model_.coreNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - coreStarted).count();
    // Imported modules' declarations first (they come from their interfaces),
    // then the unit's own, which shadow them.
    loadImports(unit->imports, "", nullptr);
    collect(unit);
    NodeSet seenAttributes;
    checkAttributeNames(unit, seenAttributes);
    checkUseNames();
    exporting_ = false;
    // By index: resolving and checking add to these lists (the first `File` adds its class and messages).
    for (size_t i = 0; i < model_.enums.size(); ++i) {
        const auto info = model_.enums[i].get();
        resolveEnum(info);
    }
    for (size_t i = 0; i < model_.namedTypes.size(); ++i) {
        const auto info = model_.namedTypes[i].get();
        resolveNamedType(info);
    }
    // Enums first: resolving a record looks into the enums it holds.
    checkValueTypes(false);
    for (size_t i = 0; i < model_.records.size(); ++i) {
        const auto record = model_.records[i].get();
        resolveRecord(record);
    }
    checkValueTypes(true);
    resolveBlankClasses();
    for (size_t i = 0; i < model_.classes.size(); ++i) {
        const auto info = model_.classes[i].get();
        resolveClass(info);
    }
    for (size_t i = 0; i < model_.classes.size(); ++i) {
        const auto info = model_.classes[i].get();
        if (info->decl == nullptr) {
            continue;
        }
        // An imported class's messages are declared as part of its module.
        unitModule_ = const_cast<ModuleInfo*>(info->origin.module);
        unitProgram_ = unitModule_ != nullptr ? &unitModule_->program : &model_.program;
        declareClassMembers(info, info->decl->members);
    }
    declareExtensions();
    unitModule_ = nullptr;
    unitProgram_ = &model_.program;
    exporting_ = false;
    completeClasses();
    completeBlankClasses();
    finishedCopies_ = model_.genericCopies.size();
    for (size_t i = 0; i < model_.classes.size(); ++i) {
        const auto info = model_.classes[i].get();
        resolveDefaultable(info);
    }
    checkLongChains();
    if (isBlockCheck_) {
        readRequirements();
    }
    for (size_t i = 0; i < model_.classes.size(); ++i) {
        const auto info = model_.classes[i].get();
        if (lateClasses_.count(info) == 0) {
            checkFieldInitializers(info);
        }
    }
    if (isBlockCheck_) {
        finishBlockCheck();
        return;
    }
    for (size_t i = 0; i < model_.constants.size(); ++i) {
        const auto constant = model_.constants[i].get();
        checkConstant(constant);
    }
    for (size_t i = 0; i < model_.threadLocals.size(); ++i) {
        ensureChecked(model_.threadLocals[i]->maker);
    }
    for (size_t i = 0; i < model_.compileTimeItems.size(); ++i) {
        const auto item = model_.compileTimeItems[i].get();
        if (item->kind == CompileTimeItem::Kind::block && item->context == nullptr) {
            LookupScope scope(*this, item->origin);
            checkCompileTimeItem(item, nullptr);
        }
    }
    for (MessageInfo* message : model_.program.messages) {
        ensureChecked(message);
    }
    for (MessageInfo* message : model_.platform.messages) {
        ensureChecked(message);
    }
    // By index: a send of a generic extension's message makes one more.
    for (size_t i = 0; i < model_.extensions.size(); ++i) {
        const ExtensionInfo* extension = model_.extensions[i].get();
        for (size_t j = 0; j < extension->messageList.size(); ++j) {
            if (!extension->messageList[j]->imported) {
                ensureChecked(extension->messageList[j]);
            }
        }
    }
    for (size_t i = 0; i < model_.messages.size(); ++i) {
        const auto message = model_.messages[i].get();
        const bool isLate = message->extension != nullptr && message->origin.copy != nullptr;
        if ((message->owner != nullptr || isLate) && (!message->isRequired || message->contractOnly) && message->decl != nullptr) {
            ensureChecked(message);
        }
    }

    finalizePendingContainers();
    resolvePendingDefers(nullptr, false);
    checkFailingMessages();
    checkUnbuildable();
    checkCTypes();
    describeHiddenSubclasses();
    checkExports(unit);
    checkReflector(unit);
    resolveBlockMeta();
    if (diagnostics_.errorCount() == 0) {
        analyzeEscapes(model_, diagnostics_);
        findHeldReads();
        answerBlockMeta();
        checkCapturedAlignment();
        for (const auto& message : model_.messages) {
            if (message->isDestroy && message->selfEscapes && !message->imported) {
                error(message->decl->selectorRange, "sema.destroyKeepsSelf",
                      "'destroy' can't keep 'self' (store it, return it or hand it to something that keeps it): the object is "
                      "going away, and a reference kept now would point at it after it's gone");
            }
        }
    }
    if (diagnostics_.errorCount() == 0) {
        checkExecutors();
    }
    if (diagnostics_.errorCount() == 0) {
        analyzeEffects(model_, diagnostics_, checkInterruptHandlers());
    }

    if (unit->unitKind == UnitKind::program && options_.freestanding) {
        checkFreestandingEntry(unit);
    }
    else if (unit->unitKind == UnitKind::program && model_.program.main == nullptr) {
        error(unit->nameRange, "sema.noMain",
              "program '" + unit->name + "' has no entry point; add 'msg main: (args: array) -> int32 { ... }'");
    }
    if (diagnostics_.errorCount() == 0) {
        checkConstantTraps();
    }
    if (diagnostics_.errorCount() == 0) {
        checkUnusedLocals();
        findKeptBlocks(model_, diagnostics_, sourceText(), isBlockCheck_);
    }
}

void Analyzer::collect(const Unit* unit)
{
    std::vector<UnitItem> items = unitItems(unit);
    resolveUses(unit);
    LookupScope scope(*this, Origin{unitModule_, false, ""});
    for (const UnitItem& unitItem : items) {
        const Node* item = unitItem.node;
        exporting_ = unitItem.inInterface;
        space_ = unitItem.space;
        if (auto record = nodeCast<RecordDecl>(item)) {
            declareRecord(record);
        }
        else if (auto classDecl = nodeCast<ClassDecl>(item)) {
            declareClass(classDecl);
        }
        else if (auto enumDecl = nodeCast<EnumDecl>(item)) {
            declareEnum(enumDecl);
        }
        else if (auto typeDecl = nodeCast<TypeAliasDecl>(item)) {
            declareNamedType(typeDecl);
        }
        else if (auto generic = nodeCast<GenericDecl>(item)) {
            declareGeneric(generic);
        }
        else if (auto statement = nodeCast<ExpressionStmt>(item); statement != nullptr && hasAttribute(statement, "executor")) {
            declareExecutor(statement);
        }
    }
    // A message's types are read as it's declared, so that waits until the generic classes they may name are made.
    std::vector<std::function<void()>> messages;
    std::vector<UnitItem> messageItems;
    for (const UnitItem& unitItem : items) {
        const Node* item = unitItem.node;
        exporting_ = unitItem.inInterface;
        space_ = unitItem.space;
        switch (item->kind) {
        case NodeKind::recordDecl:
        case NodeKind::classDecl:
        case NodeKind::genericDecl:
        case NodeKind::error:
            break;
        case NodeKind::messageDecl:
            messages.push_back([this, decl = static_cast<const MessageDecl*>(item)]() {
                if (!space_.empty()) {
                    error(decl->selectorRange, "sema.invalidNamespace",
                          "'" + decl->selector + "' belongs at unit level: a namespace holds declarations, and isn't something messages are sent to");
                    return;
                }
                declareMessage(decl);
            });
            messageItems.push_back(unitItem);
            break;
        case NodeKind::extendsDecl: {
            auto decl = static_cast<const ExtendsDecl*>(item);
            auto target = nodeCast<TypeName>(decl->target);
            std::string name = target != nullptr ? target->name : "";
            bool unitMessages = !unitProgram_->name.empty() && name == unitProgram_->name;
            bool platform = name == "Platform" && !lookupName(name);
            if ((unitMessages || platform) && !space_.empty()) {
                error(decl->target, "sema.invalidNamespace",
                      "'extends " + name + "' belongs at unit level: a namespace holds declarations, and isn't something messages are sent to");
                break;
            }
            if (unitMessages || platform) {
                messages.push_back([this, decl, unitMessages]() { unitMessages ? declareProgramMessages(decl) : declarePlatformHooks(decl); });
                messageItems.push_back(unitItem);
            }
            else {
                // Declared once every type is resolved.
                pendingExtensions_.push_back({decl, unitModule_, exporting_, space_});
            }
            break;
        }
        case NodeKind::enumDecl:
        case NodeKind::typeAliasDecl:
            break;
        case NodeKind::expressionStmt:
            if (!hasAttribute(item, "executor")) {
                unsupported(item, "code and variables at unit level", "a later phase; put the code in a message, or declare a constant 'NAME := value;'");
            }
            break;
        case NodeKind::assignment:
        case NodeKind::variableDecl:
            if (hasAttribute(item, "constant")) {
                declareConstant(item);
                break;
            }
            if (hasAttribute(item, "threadLocal")) {
                declareThreadLocal(item);
                break;
            }
            error(item, "sema.unitLevelVariable",
                  "a unit-level declaration must be a constant: '@[constant] NAME := value;' or '@[constant] name: T := value;', or a variable "
                  "each thread has its own of: '@[threadLocal] name: T;' (there are no variables all threads share)");
            break;
        case NodeKind::statementGroup:
            if (hasAttribute(item, "compiletime")) {
                declareUnitBlock(static_cast<const StatementGroup*>(item));
                break;
            }
            error(item, "sema.unitLevelCode", "statements at unit level run at compile time: mark the group '@[compiletime] { … }'");
            break;
        default:
            unsupported(item, "code and variables at unit level", "a later phase; put the code in a message, or declare a constant 'NAME := value;'");
            break;
        }
    }
    space_.clear();
    fillInGenerics(items);
    for (size_t i = 0; i < messages.size(); ++i) {
        exporting_ = messageItems[i].inInterface;
        space_ = messageItems[i].space;
        messages[i]();
    }
}

void Analyzer::declareRecord(const RecordDecl* decl)
{
    // A filled-in generic's name can't be written as a declaration's; copyType keeps them apart.
    if (lookupCopy_ == nullptr && declaredHere(decl->name)) {
        error(decl->nameRange, "sema.redeclared", "'" + decl->name + "' is already declared");
        return;
    }
    auto record = std::make_unique<RecordInfo>();
    record->name = decl->name;
    record->origin = currentOrigin();
    record->decl = decl;
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "packed" && attribute->value == nullptr) {
            record->packed = true;
        }
        else if (attribute->name == "union" && attribute->value == nullptr) {
            record->isUnion = true;
        }
        else if (attribute->name == "align") {
            alignAttribute(attribute, record->align);
        }
        else {
            misplacedAttribute(attribute, "the record attribute '@[" + attribute->name + "]'");
        }
    }
    record->type = types_.addRecord(record.get());
    model_.records.push_back(std::move(record));
}

void Analyzer::resolveRecord(RecordInfo* record)
{
    LookupScope scope(*this, record->origin);
    if (record->resolved) {
        return;
    }
    if (record->resolving) {
        error(record->decl->nameRange, "sema.recursiveRecord", "record '" + record->name + "' contains itself");
        return;
    }
    DepthScope depth(*this, record->decl->nameRange);
    if (!depth) {
        return;
    }
    record->resolving = true;
    const RecordDecl* decl = record->decl;
    if (decl->base != nullptr) {
        const Type* base = resolveType(decl->base);
        if (base->kind == TypeKind::record && (record->isUnion || base->record->isUnion)) {
            error(decl->base, "sema.invalidBase",
                  record->isUnion ? "a @[union] record's fields all start at offset 0, so it can't inherit another record's fields"
                                  : "'" + base->record->name + "' is a @[union], so it can't be inherited; embed it as a field instead");
        }
        else if (base->kind == TypeKind::record) {
            resolveRecord(base->record);
            if (!base->record->resolving) {
                record->fields = base->record->fields;
            }
        }
        else if (base->kind != TypeKind::error) {
            error(decl->base, "sema.invalidBase", "a record can only inherit another record, not '" + typeName(base) + "'");
        }
    }
    size_t ownFields = 0;
    for (const Node* node : decl->fields) {
        auto field = nodeCast<FieldDecl>(node);
        if (field == nullptr) {
            continue;
        }
        if (record->field(field->name) != nullptr) {
            error(field->nameRange, "sema.redeclared", "record '" + record->name + "' already has a field '" + field->name + "'");
            continue;
        }
        uint64_t fieldAlign = 0;
        const Attribute* bitsAttribute = nullptr;
        for (const Attribute* attribute : field->attributes) {
            if (attribute->name == "align") {
                alignAttribute(attribute, fieldAlign);
                continue;
            }
            if (attribute->name == "bits") {
                bitsAttribute = attribute;
                continue;
            }
            if (isLockAttribute(attribute)) {
                error(attribute, "sema.invalidAttribute",
                      "a record is a value, copied whenever it's passed, so it has nothing to share; put the @[" + attribute->name +
                          "] field in a class");
                continue;
            }
            misplacedAttribute(attribute, "the field attribute '@[" + attribute->name + "]'");
        }
        if (field->initializer != nullptr) {
            unsupported(field->initializer, "default values for record fields", "a later phase");
        }
        const Type* type = resolveType(field->type);
        requireValueType(field->type, type);
        if (rejectBareBlock(field->type, type, "a record field")) {
            type = types_.error();
        }
        if (const EnumMemberInfo* member = managedPayload(type)) {
            error(field->type, "sema.referenceInRecord",
                  "records hold plain data, and '" + typeName(type) + "' can hold a reference: its member '" + member->name + "' carries a '" +
                      typeName(member->payload) + "'");
            type = types_.error();
        }
        else if (needsCleanup(type)) {
            error(field->type, "sema.referenceInRecord",
                  "records hold plain data; a '" + typeName(type) +
                      "' (a reference-counted value: an object, string, container or block) can't be a record field");
            type = types_.error();
        }
        if (type->pending) {
            error(field->type, "sema.invalidElementType", "records hold plain data; containers can't be record fields");
            type = types_.error();
        }
        if (type->kind == TypeKind::classObject) {
            error(field->type, "sema.invalidElementType", "a Class has no default, so it can't be a record field; use a class instead");
            type = types_.error();
        }
        if (isNonNullWord(type)) {
            error(field->type, "sema.invalidElementType",
                  std::string("records start zero-filled and a ") + nonNullWordName(type) + " is never null, so a record's " + nonNullWordName(type) +
                      " field must be optional: '[" + typeName(type) + "]?'");
            type = types_.error();
        }
        if (type->kind == TypeKind::record) {
            resolveRecord(type->record);
            if (type->record->resolving) {
                type = types_.error();
            }
        }
        FieldInfo info;
        info.name = field->name;
        info.type = type;
        info.index = static_cast<uint32_t>(record->fields.size());
        info.decl = field;
        info.align = fieldAlign;
        if (record->packed && fieldAlign != 0) {
            error(field->nameRange, "sema.invalidAttribute", "'@[align:]' on a field of a @[packed] record isn't supported yet");
            info.align = 0;
        }
        if (record->isUnion && fieldAlign != 0) {
            error(field->nameRange, "sema.invalidAttribute",
                  "every field of a @[union] starts at offset 0; put '@[align:]' on the union itself");
            info.align = 0;
        }
        if (bitsAttribute != nullptr) {
            assignBitField(bitsAttribute, record, info, ownFields);
        }
        record->fields.push_back(info);
        ++ownFields;
    }
    if (record->isUnion && record->packed) {
        error(decl->nameRange, "sema.invalidAttribute", "a @[union] has no padding between fields to drop, so it can't be @[packed]");
        record->packed = false;
    }
    if (record->isUnion && record->fields.empty()) {
        error(decl->nameRange, "sema.invalidAttribute", "a @[union] needs at least one field");
    }
    if (record->packed && record->align != 0) {
        error(decl->nameRange, "sema.invalidAttribute", "'@[align:]' together with '@[packed]' isn't supported yet");
        record->align = 0;
    }
    record->resolving = false;
    record->resolved = true;
}

// A boxed variable lives in a heap box, and a heap closure keeps copies of what
// it captures: neither can hold a value that needs more than 16-byte alignment.
void Analyzer::checkCapturedAlignment()
{
    auto alignment = [](const LocalInfo* local) { return std::max<uint64_t>(local->align, heapAlignmentOf(local->type)); };
    for (const auto& local : model_.locals) {
        if (local->decl != nullptr && model_.boxedLocals.count(local.get()) != 0 && alignment(local.get()) > 16) {
            error(local->decl, "sema.alignTooLarge",
                  "'" + local->name + "' needs " + std::to_string(alignment(local.get())) +
                      "-byte alignment, but a block that outlives this frame shares it through a 16-byte-aligned heap box");
        }
    }
    for (const auto& block : model_.blockInfos) {
        if (block->inlined || model_.stackBlocks.count(block.get()) != 0) {
            continue;
        }
        for (const LocalInfo* captured : block->captures) {
            if (alignment(captured) > 16) {
                error(block->node, "sema.alignTooLarge",
                      "this block outlives its frame and keeps '" + captured->name + "' in a 16-byte-aligned heap closure, but it needs " +
                          std::to_string(alignment(captured)) + "-byte alignment");
            }
        }
    }
}

bool Analyzer::fitsHeapAlignment(const Node* site, const Type* type, const std::string& what)
{
    uint64_t alignment = heapAlignmentOf(type);
    if (alignment <= 16) {
        return true;
    }
    error(site, "sema.alignTooLarge",
          "'" + typeName(type) + "' needs " + std::to_string(alignment) + "-byte alignment, but " + what +
              " is only 16-byte aligned; keep it in a variable, a record field or a fixed array");
    return false;
}

// `@[align: n]`: a power of two from 1 to 4096 (a page); false (with an error) otherwise.
void Analyzer::checkBitFieldLiteral(const Node* value, const FieldInfo* field)
{
    auto literal = nodeCast<IntegerLiteral>(value);
    if (field == nullptr || field->bitWidth == 0) {
        return;
    }
    if (literal == nullptr) {
        bitFieldValues_[value] = field;
        return;
    }
    bool isSigned = canonical(field->type)->isSigned;
    uint32_t width = field->bitWidth;
    uint64_t limit = isSigned ? (uint64_t{1} << (width - 1)) : (width == 64 ? 0 : uint64_t{1} << width);
    bool fits = isSigned ? (literal->negative ? literal->value <= limit : literal->value < limit) : (width == 64 || literal->value < limit);
    if (!fits) {
        error(value, "sema.literalOutOfRange",
              "'" + field->name + "' is a " + std::to_string(width) + "-bit field, so it holds " +
                  (isSigned ? std::to_string(-static_cast<int64_t>(limit)) + " to " + std::to_string(limit - 1)
                            : "0 to " + std::to_string(limit - 1)));
    }
}

void Analyzer::assignBitField(const Attribute* attribute, const RecordInfo* record, FieldInfo& info, size_t ownFields)
{
    const Type* type = canonical(info.type);
    if (type == types_.error()) {
        return;
    }
    if (type->kind != TypeKind::integer) {
        error(attribute, "sema.invalidAttribute",
              "a bit-field holds an integer (as C's 'unsigned x : 3;' does), so '" + typeName(info.type) + "' can't be one");
        return;
    }
    auto value = nodeCast<IntegerLiteral>(attribute->value);
    uint64_t width = value != nullptr && !value->negative ? value->value : 0;
    if (width == 0 || width > type->bits) {
        error(attribute, "sema.invalidAttribute",
              "'@[bits: n]' takes a width from 1 to " + std::to_string(type->bits) + " for a '" + typeName(info.type) + "'");
        return;
    }
    if (record->isUnion) {
        error(attribute, "sema.invalidAttribute", "bit-fields in a @[union] aren't supported; put them in a record that the union holds");
        return;
    }
    if (info.align != 0) {
        error(attribute, "sema.invalidAttribute", "'@[align:]' and '@[bits:]' can't be combined on one field");
        return;
    }
    info.bitWidth = static_cast<uint32_t>(width);
    // MSVC's rule: a bit-field shares the previous one's unit while the types have the same
    // size and the bits fit; otherwise it opens a unit of its own type.
    if (ownFields > 0) {
        const FieldInfo& previous = record->fields.back();
        if (previous.bitWidth != 0 && canonical(previous.type)->bits == type->bits && previous.bitOffset + previous.bitWidth + width <= type->bits) {
            info.continuesUnit = true;
            info.bitOffset = previous.bitOffset + previous.bitWidth;
        }
    }
}

bool Analyzer::alignAttribute(const Attribute* attribute, uint64_t& align)
{
    auto value = nodeCast<IntegerLiteral>(attribute->value);
    uint64_t n = value != nullptr && !value->negative ? value->value : 0;
    if (n == 0 || n > 4096 || (n & (n - 1)) != 0) {
        error(attribute, "sema.invalidAttribute", "'@[align: n]' takes a power of two from 1 to 4096, such as '@[align: 64]'");
        return false;
    }
    align = n;
    return true;
}

// ---------------------------------------------------------------------------
// classes and protocols

void Analyzer::declareClass(const ClassDecl* decl)
{
    if (lookupCopy_ == nullptr && declaredHere(decl->name)) {
        error(decl->nameRange, "sema.redeclared", "'" + decl->name + "' is already declared");
        return;
    }
    auto info = std::make_unique<ClassInfo>();
    info->name = decl->name;
    info->origin = currentOrigin();
    info->unitName = space_.empty() ? unitProgram_->name : unitProgram_->name + "." + space_;
    info->decl = decl;
    info->reflectLevel = settings().reflect;
    info->noalloc = settings().noalloc && !importing();
    const Attribute* reflect = nullptr;
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "protocol" && attribute->value == nullptr) {
            info->isProtocol = true;
        }
        else if ((attribute->name == "noalloc" || attribute->name == "allocates") && attribute->value == nullptr) {
            info->noalloc = attribute->name == "noalloc";
        }
        else if (attribute->name == "reflect" && reflectAttribute(attribute, info->reflectLevel)) {
            reflect = attribute;
        }
        else if (attribute->name == "shareable" && attribute->value == nullptr) {
            info->isShareable = true;
        }
        else if (attribute->name == "runsOn") {
            // resolveExecutor
        }
        else if (attribute->name == "open") {
            applyOpen(info.get(), attribute);
        }
        else if (attribute->name == "extensionsInside" && attribute->value == nullptr) {
            info->extensionsInside = true;
        }
        else if (attribute->name == "contracts") {
            bool on = true;
            contractsSetting(decl, on);
        }
        else if (attribute->name == "unbuildable" && importing()) {
            readUnbuildable(info.get(), decl);
        }
        else if ((attribute->name == "subclassed" || attribute->name == "unsendable") && importing()) {
            readHiddenSubclasses(info.get(), decl);
        }
        else if (attribute->name != "reflect") {
            misplacedAttribute(attribute, "the class attribute '@[" + attribute->name + "]'");
        }
    }
    // An imported class was emitted by its module, at the level its interface records.
    if (!importing() && info->reflectLevel > options_.reflectMax) {
        if (reflect != nullptr) {
            diagnostics_.warning(reflect->range, "sema.reflectCapped",
                                 "'" + info->name + "' asks for @[reflect: " + reflectLevelName(info->reflectLevel) + "], but this build emits at most '" +
                                     reflectLevelName(options_.reflectMax) + "' (--reflect-max)");
        }
        info->reflectLevel = options_.reflectMax;
    }
    info->type = types_.addClass(info.get());
    model_.classes.push_back(std::move(info));
}

bool Analyzer::reflectAttribute(const Attribute* attribute, ReflectLevel& level)
{
    auto name = nodeCast<Identifier>(attribute->value);
    if (name == nullptr || !parseReflectLevel(name->name, level)) {
        error(attribute, "sema.invalidAttribute", "'@[reflect: …]' takes a level: none, identity, introspect or invoke");
        return false;
    }
    return true;
}

void Analyzer::addProtocols(ClassInfo* info, const std::vector<Node*>& names)
{
    for (const Node* node : names) {
        const Type* type = resolveType(node);
        if (type == types_.error()) {
            continue;
        }
        if (!isClass(type) || !type->classInfo->isProtocol) {
            error(node, "sema.notAProtocol", "'" + typeName(type) + "' isn't a protocol; mark it @[protocol] to implement it");
            continue;
        }
        if (info->isProtocol) {
            error(node, "sema.notAProtocol", "a protocol refines another protocol with 'inherits', not 'implements'");
            continue;
        }
        if (std::find(info->protocols.begin(), info->protocols.end(), type->classInfo) == info->protocols.end()) {
            info->protocols.push_back(type->classInfo);
        }
    }
}

void Analyzer::resolveClass(ClassInfo* info)
{
    LookupScope scope(*this, info->origin);
    if (info->resolved) {
        return;
    }
    if (info->resolving) {
        error(info->decl->nameRange, "sema.recursiveClass", "'" + info->name + "' inherits from itself");
        return;
    }
    DepthScope depth(*this, info->decl->nameRange);
    if (!depth) {
        return;
    }
    info->resolving = true;
    const ClassDecl* decl = info->decl;
    if (decl->superclass != nullptr) {
        const Type* base = resolveType(decl->superclass);
        if (isClass(base)) {
            ClassInfo* parent = base->classInfo;
            if (parent->blankNumber == 0) {
                resolveClass(parent);
            }
            if (parent->blankNumber != 0) {
                error(decl->superclass, "sema.invalidBase", "a class can only inherit another class, not '" + parent->name + "'");
            }
            else if (info->isProtocol != parent->isProtocol) {
                error(decl->superclass, "sema.invalidBase",
                      info->isProtocol ? "a protocol can only inherit (refine) another protocol"
                                       : "a class can't inherit a protocol; use 'implements " + parent->name + "'");
            }
            else if (!parent->resolved) {
                // Reported: inheriting from itself, or too long a chain.
            }
            else if (info->isProtocol) {
                info->protocols.push_back(parent);
            }
            else if (homeOf(parent->origin) != homeOf(info->origin) && !(parent->isOpen && parent->origin.copy == nullptr)) {
                error(decl->superclass, "sema.closedClass",
                      "'" + parent->name + "' is a class of module '" + (homeOf(parent->origin) != nullptr ? homeOf(parent->origin)->name : std::string("?")) +
                          (parent->origin.copy != nullptr ? "' made from a generic block, and other modules can't inherit those yet"
                                                          : "' that isn't '@[open]', so only that module can inherit it") +
                          "; implement one of its protocols instead");
            }
            else {
                refuseInherited(info, parent);
                info->superclass = parent;
                parent->subclasses.push_back(info);
                info->fields = parent->fields;
            }
        }
        else if (base != types_.error()) {
            error(decl->superclass, "sema.invalidBase", "a class can only inherit another class, not '" + typeName(base) + "'");
        }
    }
    addProtocols(info, decl->protocols);
    resolveShareable(info);
    resolveExecutor(info);

    for (const Node* member : decl->members) {
        auto group = nodeCast<FieldGroup>(member);
        if (group == nullptr) {
            continue;
        }
        if (info->isProtocol) {
            error(group, "sema.protocolField", "protocols declare messages only; they can't have fields");
            continue;
        }
        for (const Node* node : group->fields) {
            auto field = nodeCast<FieldDecl>(node);
            if (field == nullptr) {
                continue;
            }
            if (info->field(field->name) != nullptr) {
                error(field->nameRange, "sema.redeclared", "'" + info->name + "' already has a field '" + field->name + "'");
                continue;
            }
            // In an interface, @[initialized] stands in for the initializer the module has.
            const Node* initializer = field->initializer;
            for (const Attribute* attribute : field->attributes) {
                if (info->origin.module != nullptr && attribute->name == "initialized") {
                    initializer = attribute;
                    continue;
                }
                if (isOwnershipAttribute(attribute) || isLockAttribute(attribute)) {
                    continue;
                }
                misplacedAttribute(attribute, "the field attribute '@[" + attribute->name + "]'");
            }
            const Type* type = resolveType(field->type);
            requireValueType(field->type, type);
            if (type != types_.error() && !fitsHeapAlignment(field->type, type, "an object")) {
                type = types_.error();
            }
            if (rejectBareBlock(field->type, type, "the type of a field")) {
                type = types_.error();
            }
            FieldInfo fieldInfo;
            fieldInfo.ownership = ownershipOf(field, type, false);
            fieldInfo.name = field->name;
            fieldInfo.type = type;
            fieldInfo.index = static_cast<uint32_t>(info->fields.size());
            fieldInfo.decl = field;
            fieldInfo.owner = info;
            fieldInfo.isPublic = group->visibility != Visibility::privateScope;
            fieldInfo.onlyReadable = group->visibility == Visibility::readableScope;
            fieldInfo.initializer = initializer;
            applyFieldLock(field, info, fieldInfo);
            info->fields.push_back(fieldInfo);
        }
    }
    addDeferredWork(info);
    resolveSynchronized(info);
    info->resolving = false;
    info->resolved = true;
}

// A shareable class's whole chain is shareable (design §10.4 decision 6): an ordinary
// base's messages assume nobody else is inside the object.
void Analyzer::resolveShareable(ClassInfo* info)
{
    bool written = info->isShareable;
    if (info->isProtocol) {
        if (written || info->extensionsInside) {
            error(info->decl->nameRange, "sema.invalidAttribute",
                  "a protocol has no objects of its own; mark the classes that implement it @[shareable]");
        }
        info->isShareable = false;
        info->extensionsInside = false;
        return;
    }
    ClassInfo* parent = info->superclass;
    if (parent != nullptr && parent->isShareable) {
        info->isShareable = true;
        info->extensionsInside = info->extensionsInside || parent->extensionsInside;
    }
    else if (parent != nullptr && written) {
        error(info->decl->superclass, "sema.shareableBase",
              "@[shareable] '" + info->name + "' can't inherit '" + parent->name +
                  "', which isn't shareable: its messages assume nobody else is inside the object. Make '" + parent->name +
                  "' @[shareable] too, or hold one in a private field");
    }
    if (info->extensionsInside && !info->isShareable) {
        error(info->decl->nameRange, "sema.invalidAttribute",
              "@[extensionsInside] needs @[shareable]: only a shareable class has an inside for extensions to run in");
        info->extensionsInside = false;
    }
}

void Analyzer::declareParams(MessageInfo* message, const MessageDecl* decl)
{
    for (const Node* node : decl->params) {
        auto param = static_cast<const MessageParam*>(node);
        const Type* type = resolveType(param->type);
        if (type->kind == TypeKind::blockToInfer) {
            type = types_.pendingBlock();
        }
        bool mainArgs = message->isMain && type->kind == TypeKind::array && type->pending;
        if (mainArgs) {
            type = types_.arrayOf(types_.string());
        }
        else if (type->pending && isDynamicContainer(type)) {
            error(param->type, "sema.cannotInferElement",
                  "write the element type of parameter '" + param->name + "', such as '(" + param->name + ": " + type->name +
                      (type->kind == TypeKind::hashtable ? " keys: K values: V)'" : " of: T)'") +
                      "; specialising messages per element type is planned");
            type = types_.error();
        }
        if (!mainArgs) {
            requireValueType(param->type, type);
        }
        auto local = std::make_unique<LocalInfo>();
        local->name = param->name;
        local->type = type;
        local->decl = param;
        local->nameRange = param->nameRange;
        local->isParameter = true;
        local->readOnly = true;
        local->index = static_cast<uint32_t>(message->locals.size());
        message->params.push_back(local.get());
        message->locals.push_back(local.get());
        model_.localRefs[param->id] = local.get();
        model_.locals.push_back(std::move(local));
    }
    // `-> Self` and `-> Self?` only, not `array of: Self`.
    auto optional = nodeCast<OptionalType>(decl->returnType);
    const bool isName = nodeCast<TypeName>(optional != nullptr ? optional->inner : decl->returnType) != nullptr;
    selfResult_ = isName && !message->isInstance && message->self != nullptr ? message->owner : nullptr;
    message->returnType = decl->returnType != nullptr ? resolveType(decl->returnType) : types_.voidType();
    selfResult_ = nullptr;
    if (decl->returnType != nullptr) {
        requireValueType(decl->returnType, message->returnType);
        if (rejectBareBlock(decl->returnType, message->returnType, "a message's return type")) {
            message->returnType = types_.error();
        }
    }
}

// `p count: v` was the setter before `p count := v` (phase 15).
void Analyzer::reportSetterSyntax(SourceRange selectorRange, const std::string& name)
{
    diagnostics_.error(selectorRange, "sema.setterSyntax", "write the setter as '" + name + " := …'; '" + name + ":' would be an ordinary keyword message",
                       {FixIt{selectorRange, name + " :="}});
}

// `msg count := n:T { … }`: an instance message with one parameter and no result.
bool Analyzer::checkSetterDecl(const MessageDecl* decl, bool isStatic)
{
    if (decl->returnType != nullptr) {
        error(decl->returnType, "sema.invalidSetter", "a setter answers nothing; remove the '->' result");
        return false;
    }
    for (const char* attribute : {"async", "deferred", "interrupt"}) {
        if (hasAttribute(decl, attribute)) {
            error(decl->selectorRange, "sema.invalidSetter", std::string("a setter can't be @[") + attribute + "]");
            return false;
        }
    }
    if (isStatic) {
        error(decl->selectorRange, "sema.invalidSetter", "a setter is an instance message; there's no class-side state for it to set");
        return false;
    }
    return true;
}

// `=` and `<>` on objects always compare identity, so a declaration would never be sent.
bool Analyzer::refuseReserved(const MessageDecl* decl)
{
    if (isBitwiseOperator(decl->selector) || decl->selector == "shl" || decl->selector == "shr") {
        error(decl->selectorRange, "sema.reservedSelector", "'" + decl->selector + "' works on integers and bools only, and can't be declared");
        return true;
    }
    if (decl->selector != "=" && decl->selector != "<>") {
        return false;
    }
    error(decl->selectorRange, "sema.reservedSelector",
          "'" + decl->selector + "' on objects always compares identity and can't be declared; to compare values, declare a keyword message such as 'sameAs:'");
    return true;
}

MessageInfo* Analyzer::declareMethod(ClassInfo* info, const MessageDecl* decl, bool isPrivate)
{
    bool isStatic = hasAttribute(decl, "static") || hasAttribute(decl, "extern");
    if (!isStatic && (decl->selector == "init" || decl->selector == "destroy" || decl->selector == "copy")) {
        refuseOverride(decl, decl->selector == "copy" ? "every class has its own 'copy', generated unless it declares one"
                                                      : "every class's own '" + decl->selector + "' runs, so none replaces another");
    }
    if (info->isProtocol && hasAttribute(decl, "interrupt")) {
        error(decl->selectorRange, "sema.invalidInterrupt", "a protocol can't declare interrupt handlers; declare them in a class");
        return nullptr;
    }
    // `init:`-style selectors too, so an init with arguments gets the explanation.
    if (decl->selector == "init" || decl->selector.rfind("init:", 0) == 0) {
        return declareInit(info, decl, isStatic);
    }
    if (decl->selector == "destroy") {
        return declareDestroy(info, decl, isStatic);
    }
    auto& table = isStatic ? info->classMethods : info->methods;
    if (decl->selector == "class" || decl->selector == "supports:" || (!isStatic && decl->selector == "isOnStack")) {
        error(decl->selectorRange, "sema.reservedSelector",
              "'" + decl->selector + "' is built in" + (decl->selector == "supports:" ? "" : " (reflection)") + " and can't be declared");
        return nullptr;
    }
    if (refuseReserved(decl)) {
        return nullptr;
    }
    if (table.count(decl->selector) != 0) {
        error(decl->selectorRange, "sema.redeclared", "'" + info->name + "' already declares '" + decl->selector + "'");
        return nullptr;
    }
    if (info->isProtocol && isStatic) {
        unsupported(decl, "class-side messages in protocols", "a later phase");
        return nullptr;
    }
    const bool contractOnly = !isStatic && isContractOnly(decl);
    const bool isAbstract = !info->isProtocol && (importing() ? hasAttribute(decl, "abstract") : !isStatic && (decl->body == nullptr || contractOnly));
    if (decl->body == nullptr && !info->isProtocol && !importing() && !hasAttribute(decl, "extern")) {
        const char* const what = isStatic                             ? "a class-side message"
                                 : hasAttribute(decl, "interrupt")   ? "an interrupt handler"
                                 : hasAttribute(decl, "deferred")    ? "a @[deferred] message"
                                 : hasAttribute(decl, "compiletime") ? "a @[compiletime] message"
                                                                     : nullptr;
        if (what != nullptr) {
            error(decl->selectorRange, "sema.missingBody",
                  "'" + decl->selector + "' needs a body: " + what + " can't be left to the subclasses");
        }
    }
    if (!importing() && hasAttribute(decl, "abstract")) {
        error(decl->selectorRange, "sema.invalidAttribute", "an abstract message is written without a body, not with '@[abstract]'");
    }

    auto message = std::make_unique<MessageInfo>();
    message->selector = decl->selector;
    message->decl = decl;
    message->owner = info;
    message->isInstance = !isStatic;
    // In an interface a protocol default has no body; @[default] marks it.
    bool hasBody = (decl->body != nullptr && !contractOnly) || (importing() && hasAttribute(decl, "default"));
    message->isProtocolDefault = info->isProtocol && hasBody;
    message->isRequired = info->isProtocol ? !hasBody : isAbstract;
    message->contractOnly = contractOnly;
    message->overflow =
        overflowFrom(decl, settings().overflow,
                     {"overflow", "open", "static", "override", "mutating", "compiletime", "keeps", "holds", "default", "abstract", "extern", "symbol", "strings", "variadic", "interrupt", "async", "runsOn", "private", "deferred",
                      "fails", "abiFails", "contracts", "contract", "contractFrame", "receiver", "noalloc", "allocates"});
    if (!importing() && hasAttribute(decl, "private")) {
        error(decl->selectorRange, "sema.invalidAttribute", "a private message is written in the class's 'private { }' section, not with '@[private]'");
    }
    refuseMutating(decl);
    message->isOverride = hasAttribute(decl, "override");
    message->compileTimeOnly = hasAttribute(decl, "compiletime");
    message->isPrivate = isPrivate || hasAttribute(decl, "private");
    message->symbolName = "bob." + info->unitName + "." + info->name + (isStatic ? ".class." : ".") + selectorSymbol(decl->selector);
    message->origin = info->origin;
    if (decl->messageKind == MessageKind::setter && !checkSetterDecl(decl, isStatic)) {
        return nullptr;
    }

    // C and the CPU enter their messages without a class.
    if (message->isInstance || (!hasAttribute(decl, "extern") && !hasAttribute(decl, "interrupt"))) {
        auto self = std::make_unique<LocalInfo>();
        self->name = "self";
        self->type = message->isInstance ? info->type : types_.classOf(info->type);
        self->isParameter = true;
        self->readOnly = true;
        message->self = self.get();
        message->locals.push_back(self.get());
        model_.locals.push_back(std::move(self));
    }
    declareParams(message.get(), decl);
    applyExtern(message.get(), decl);
    applyInterrupt(message.get(), decl);
    applyAsync(message.get(), decl);
    applyRunsOn(message.get(), decl);
    applyDeferred(message.get(), decl);
    applyNoalloc(message.get(), decl, info->noalloc);
    if (importing()) {
        applyInterfaceAttributes(message.get(), decl);
    }
    applyFailsAttribute(message.get(), decl);
    applyOpen(message.get(), decl);

    MessageInfo* raw = message.get();
    table[raw->selector] = raw;
    (raw->isInstance ? info->methodList : info->classMethodList).push_back(raw);
    model_.messages.push_back(std::move(message));
    return raw;
}

void Analyzer::declareClassMembers(ClassInfo* info, const std::vector<Node*>& members)
{
    LookupScope scope(*this, info->origin);
    for (const Node* member : members) {
        if (auto message = nodeCast<MessageDecl>(member)) {
            declareMethod(info, message);
            continue;
        }
        auto group = nodeCast<FieldGroup>(member);
        if (group == nullptr || info->isProtocol) {
            continue;
        }
        for (const Node* node : group->fields) {
            auto message = nodeCast<MessageDecl>(node);
            if (message == nullptr) {
                continue;
            }
            declareMethod(info, message, group->visibility == Visibility::privateScope);
        }
    }
}

// Every block type written is a type of its own, so two of one shape are the same here.
bool Analyzer::sameType(const Type* a, const Type* b) const
{
    if (a == b) {
        return true;
    }
    if (isOptional(a) && isOptional(b)) {
        return sameType(canonical(a)->inner, canonical(b)->inner);
    }
    return isBlock(canonical(a)) && isBlock(canonical(b)) && types_.blockShape(a) == types_.blockShape(b);
}

bool Analyzer::sameSignature(const MessageInfo* a, const MessageInfo* b) const
{
    // `Self` in each class is that class's own.
    const bool bothSelf = isSelfType(a->returnType) && isSelfType(b->returnType) && a->returnType->kind == b->returnType->kind;
    if (a->params.size() != b->params.size() || (!sameType(a->returnType, b->returnType) && !bothSelf)) {
        return false;
    }
    for (size_t i = 0; i < a->params.size(); ++i) {
        if (!sameType(a->params[i]->type, b->params[i]->type)) {
            return false;
        }
    }
    return true;
}

void Analyzer::misplacedAttribute(const Attribute* attribute, const std::string& what)
{
    if (lint::isKnownAttribute(attribute->name)) {
        unsupported(attribute, what, "a later phase");
    }
}

// An attribute nothing reads would be silently ignored, so a misspelling (or one bob
// doesn't have) is an error.
void Analyzer::checkAttributeNames(const Node* node, NodeSet& seen)
{
    if (node == nullptr || !seen.insert(node->id)) {
        return;
    }
    if (node->kind == NodeKind::attribute) {
        auto attribute = static_cast<const Attribute*>(node);
        if (!lint::isKnownAttribute(attribute->name)) {
            error(attribute, "sema.unknownAttribute", "'@[" + attribute->name + "]' isn't an attribute bob knows, so it would do nothing");
        }
        else if (attribute->name == "intrinsic") {
            error(attribute, "sema.coreOnly",
                  "'@[intrinsic]' names the compiler's own code for a message of a built-in type, so only bob's core can use it; write a body");
        }
    }
    for (const ChildRef& child : childrenOf(node)) {
        checkAttributeNames(child.node, seen);
    }
}

bool Analyzer::protocolExtends(const ClassInfo* protocol, const ClassInfo* base) const
{
    if (protocol == base) {
        return true;
    }
    for (const ClassInfo* parent : protocol->protocols) {
        if (protocolExtends(parent, base)) {
            return true;
        }
    }
    return false;
}

void Analyzer::completeClasses()
{
    for (const auto& info : model_.classes) {
        addOverriddenAccessors(info.get());
    }
    for (size_t i = 0; i < model_.classes.size(); ++i) {
        ClassInfo* const info = model_.classes[i].get();
        // A built-in class a signature mentions (File, ThreadOptions) was completed when it was made.
        if (info->superclass != nullptr || info->initializer != nullptr) {
            continue;
        }
        std::vector<ClassInfo*> pending{info};
        while (!pending.empty()) {
            ClassInfo* next = pending.back();
            pending.pop_back();
            completeClass(next);
            pending.insert(pending.end(), next->subclasses.rbegin(), next->subclasses.rend());
        }
    }
}

void Analyzer::checkOverride(const MessageInfo* message, const MessageInfo* inherited)
{
    const std::string overrides = "'" + message->selector + "' overrides ";
    if (!sameSignature(message, inherited)) {
        error(message->decl->selectorRange, "sema.overrideMismatch",
              overrides + "'" + inherited->owner->name + " " + message->selector + "' and must have the same parameter and return types");
    }
    else if (inherited->isAsync != message->isAsync) {
        error(message->decl->selectorRange, "sema.overrideMismatch",
              overrides + (inherited->isAsync ? "an @[async]" : "a plain") + " message of '" + inherited->owner->name + "', so it must " +
                  (inherited->isAsync ? "be @[async] too" : "not be @[async]"));
    }
    // A `@[runsOn:]` class may inherit one that runs anywhere.
    else if (inherited->executor != message->executor && (inherited->executor != nullptr || message->owner->executor != message->executor)) {
        error(message->decl->selectorRange, "sema.overrideMismatch",
              overrides + "a message of '" + inherited->owner->name + "' that " +
                  (inherited->executor != nullptr ? "is '@[runsOn: " + inherited->executor->name + "]', so it must be too" : "runs on any thread, so it can't be '@[runsOn:]'"));
    }
    else if (inherited->isPrivate != message->isPrivate) {
        error(message->decl->selectorRange, "sema.overrideMismatch",
              overrides + (inherited->isPrivate ? "a private" : "a public") + " message of '" + inherited->owner->name + "', so it must be " +
                  (inherited->isPrivate ? "private too" : "public too"));
    }
}

// A send to `self` can reach every class below, so their messages must all have its signature.
void Analyzer::checkReplacements(const ClassInfo* receiving, const MessageInfo* target)
{
    for (const ClassInfo* below : receiving->withSubclasses()) {
        auto own = below->classMethods.find(target->selector);
        if (own == below->classMethods.end() || (own->second->self != nullptr && sameSignature(own->second, target)) ||
            !clashing_.insert(own->second).second) {
            continue;
        }
        error(own->second->decl->selectorRange, "sema.overrideMismatch",
              "'" + target->selector + "' must have the same parameter and return types as '" + target->owner->name + " " + target->selector + "', because '" +
                  context_.message->owner->name + " " + context_.message->selector + "' sends it to 'self', which can be '" + below->name + "'");
    }
}

void Analyzer::refuseOverride(const MessageDecl* decl, const std::string& why)
{
    if (hasAttribute(decl, "override")) {
        error(decl->selectorRange, "sema.nothingToOverride", "'" + decl->selector + "' can't be @[override]: " + why);
    }
    if (hasAttribute(decl, "open")) {
        error(decl->selectorRange, "sema.invalidOpen", "'" + decl->selector + "' can't be @[open]: " + why);
    }
}

// `@[override]` in its place in the attributes the declaration has.
FixIt Analyzer::overrideFix(const MessageDecl* decl) const
{
    const int rank = lint::attributeRank("override");
    for (const Attribute* attribute : decl->attributes) {
        if (lint::attributeRank(attribute->name) > rank) {
            return FixIt{{attribute->range.begin, attribute->range.begin}, "override, "};
        }
    }
    if (!decl->attributes.empty()) {
        const uint32_t end = decl->attributes.back()->range.end;
        return FixIt{{end, end}, ", override"};
    }
    return FixIt{{decl->range.begin, decl->range.begin}, "@[override] "};
}

// False when a supertype it or one above it names is missing or wrong, which has its own error.
bool Analyzer::supertypesResolved(const ClassInfo* info) const
{
    for (const ClassInfo* each = info; each != nullptr; each = each->superclass) {
        const ClassDecl* decl = each->decl;
        const bool hasBase = each->isProtocol ? !each->protocols.empty() : each->superclass != nullptr;
        if (decl != nullptr && ((decl->superclass != nullptr && !hasBase) || decl->protocols.size() > each->protocols.size())) {
            return false;
        }
    }
    return true;
}

// `@[override]` says a message replaces one it inherits, so a misspelt override, or a message that a
// new one above it would capture, is an error. A protocol's required messages don't need it: there's
// nothing to replace, and leaving one out is already an error.
void Analyzer::checkOverrideMark(const ClassInfo* info, const MessageInfo* message)
{
    if (info->origin.module != nullptr || message->owner != info || message->decl == nullptr || message->isGenerated() ||
        (message->isInstance && message->selector == "copy")) {
        return;
    }
    const std::string name = "'" + message->selector + "'";
    const MessageInfo* replaced = message->overridden;
    const ClassInfo* declaring = nullptr;
    if (message->isInstance && info->superclass != nullptr) {
        replaced = info->superclass->lookup(message->selector);
        if (replaced != nullptr && replaced->isRequired) {
            declaring = replaced->owner;
            replaced = nullptr;
        }
    }
    bool isAnswered = false;
    if (message->isInstance && replaced == nullptr && declaring == nullptr && !(info->isProtocol && message->isRequired)) {
        for (const ClassInfo* protocol : info->conformedProtocols()) {
            auto found = protocol->methods.find(message->selector);
            if (found == protocol->methods.end()) {
                continue;
            }
            isAnswered = true;
            if (found->second->isProtocolDefault) {
                replaced = found->second;
                break;
            }
        }
    }
    if (replaced != nullptr) {
        // A mismatch has its own error.
        if (!message->isOverride && sameSignature(message, replaced)) {
            const std::string what = replaced->accessorField != nullptr ? "the accessor of '" + replaced->accessorField->owner->name + "'s public field '" + replaced->accessorField->name + "'"
                                     : replaced->isProtocolDefault      ? "the default of protocol '" + replaced->owner->name + "'"
                                                                        : "the one '" + info->name + "' inherits from '" + replaced->owner->name + "'";
            diagnostics_.error(message->decl->selectorRange, "sema.missingOverride",
                               name + " replaces " + what + ", so it has to say '@[override]'; if that isn't meant, give it another name", {overrideFix(message->decl)});
        }
        return;
    }
    if (!message->isOverride || !supertypesResolved(info)) {
        return;
    }
    const MessageInfo* other = !message->isInstance && info->superclass != nullptr ? info->superclass->lookupClassSide(message->selector) : nullptr;
    std::string why;
    if (other != nullptr) {
        why = "the class-side " + name + " of '" + other->owner->name + "' has other parameter or return types, so this one is a new message beside it";
    }
    else if (declaring != nullptr) {
        why = "'" + declaring->name + "' only declares it, so there's nothing to replace; leave '@[override]' out";
    }
    else if (isAnswered) {
        why = "the protocol only requires it, so there's nothing to replace; leave '@[override]' out";
    }
    else if (message->isRequired && info->isProtocol) {
        why = "a message a protocol requires has no body to replace one with";
    }
    else if (info->superclass != nullptr) {
        why = "'" + info->superclass->name + "' has no such message" + (info->conformedProtocols().empty() ? "" : ", and no protocol gives '" + info->name + "' a default for it");
    }
    else {
        why = "'" + info->name + "' has no superclass" + (info->conformedProtocols().empty() ? "" : ", and no protocol gives it a default for this");
    }
    error(message->decl->selectorRange, "sema.nothingToOverride", name + " overrides nothing: " + why);
}

void Analyzer::completeClassSide(ClassInfo* info)
{
    if (info->superclass != nullptr) {
        info->classSlots = info->superclass->classSlots;
    }
    for (MessageInfo* message : info->classMethodList) {
        if (refusesOverride(info, message)) {
            continue;
        }
        const MessageInfo* found = info->superclass != nullptr ? info->superclass->lookupClassSide(message->selector) : nullptr;
        const MessageInfo* inherited = found != nullptr && found->self != nullptr ? found : nullptr;
        if (inherited != nullptr && !sameSignature(message, inherited)) {
            inherited = nullptr;
        }
        if (inherited != nullptr && message->self == nullptr) {
            error(message->decl->selectorRange, "sema.overrideMismatch",
                  std::string(message->externC ? "a C function" : "an interrupt handler") + " can't override '" + inherited->owner->name + " " +
                      message->selector + "', which bob code sends; give it another name");
        }
        else if (inherited != nullptr && inherited->compileTimeOnly != message->compileTimeOnly) {
            error(message->decl->selectorRange, "sema.overrideMismatch",
                  "'" + message->selector + "' overrides a message of '" + inherited->owner->name + "' that " +
                      (inherited->compileTimeOnly ? "is" : "isn't") + " @[compiletime], so it must " + (inherited->compileTimeOnly ? "be too" : "not be either"));
        }
        else if (inherited != nullptr) {
            message->overridden = inherited;
            checkOverride(message, inherited);
        }
        if (inherited == nullptr || message->overridden != nullptr) {
            checkOverrideMark(info, message);
        }
        if (message->self != nullptr && info->classSlotOf(message->selector) < 0) {
            info->classSlots.push_back(message->selector);
        }
    }
}

// Runs base classes before subclasses: checks overrides and protocol
// conformance, adopts protocol default implementations, lays out the vtable.
void Analyzer::completeClass(ClassInfo* info)
{
    LookupScope scope(*this, info->origin);
    for (const MessageInfo* message : info->isProtocol ? info->methodList : std::vector<MessageInfo*>()) {
        checkOverrideMark(info, message);
    }
    if (!info->isProtocol) {
        for (MessageInfo* message : info->methodList) {
            if (refusesOverride(info, message)) {
                continue;
            }
            const MessageInfo* inherited = info->superclass != nullptr ? info->superclass->lookup(message->selector) : nullptr;
            const FieldInfo* replaced = inherited != nullptr ? inherited->accessorField : nullptr;
            if (replaced != nullptr && replaced->isAtomic) {
                error(message->decl->selectorRange, "sema.overrideMismatch",
                      "'" + message->selector + "' would replace the accessor of '" + replaced->owner->name + "'s field '" + replaced->name +
                          "', which is @[atomic]: updates such as 'incr' go straight to the field, in one step; give the message another name");
            }
            else if (replaced != nullptr && !sameSignature(message, inherited)) {
                error(message->decl->selectorRange, "sema.overrideMismatch",
                      "'" + message->selector + "' overrides the accessor of '" + replaced->owner->name + "'s public field '" + replaced->name +
                          "', so it must " + (inherited->params.empty() ? "answer '" : "take one '") + typeName(replaced->type) + "'");
            }
            else if (inherited != nullptr && !inherited->isCopy) {
                checkOverride(message, inherited);
            }
            checkOverrideMark(info, message);
        }
        answerWithAccessors(info);
        completeClassSide(info);

        std::vector<ClassInfo*> pending(info->protocols.begin(), info->protocols.end());
        std::vector<ClassInfo*> seen;
        while (!pending.empty()) {
            ClassInfo* protocol = pending.back();
            pending.pop_back();
            if (std::find(seen.begin(), seen.end(), protocol) != seen.end()) {
                continue;
            }
            seen.push_back(protocol);
            pending.insert(pending.end(), protocol->protocols.begin(), protocol->protocols.end());
            // In declaration order, so a module and its importers lay out the same vtable.
            for (MessageInfo* declared : protocol->methodList) {
                const std::string& selector = declared->selector;
                MessageInfo* found = info->lookup(selector);
                if (found == nullptr || found->owner == nullptr || found->owner->isProtocol) {
                    bool otherDefault = found != nullptr && found != declared && found->owner != nullptr && found->owner->isProtocol;
                    const FieldInfo* backing = found == nullptr || found == declared ? accessorFieldFor(info, declared) : nullptr;
                    if (backing != nullptr) {
                        addFieldAccessor(info, selector, backing);
                    }
                    else if (const FieldInfo* field = declared->isProtocolDefault && (found == nullptr || found == declared)
                                                          ? accessorFieldOf(info, selector) : nullptr) {
                        error(field->owner == info && field->decl != nullptr ? field->decl->nameRange : info->decl->nameRange, "sema.overrideMismatch",
                              "the accessor of the public field '" + field->name + "' can't take the place of the default '" + selector +
                                  "' of protocol '" + protocol->name + "', which has another type, a contract or can fail; define '" + selector +
                                  "' in '" + info->name + "'");
                    }
                    else if (declared->isRequired) {
                        error(info->decl->nameRange, "sema.missingRequiredMessage",
                              "'" + info->name + "' implements '" + protocol->name + "' but doesn't define the required message '" + selector + "'");
                    }
                    else if (otherDefault && protocolExtends(declared->owner, found->owner)) {
                        // The more specific protocol's default wins.
                        auto adopted = std::find(info->methodList.begin(), info->methodList.end(), found);
                        if (adopted != info->methodList.end()) {
                            *adopted = declared;
                        }
                        else {
                            info->methodList.push_back(declared);
                        }
                        info->methods[selector] = declared;
                    }
                    else if (otherDefault && !protocolExtends(found->owner, declared->owner)) {
                        error(info->decl->nameRange, "sema.conflictingDefaults",
                              "'" + info->name + "' gets a default '" + selector + "' from both '" + found->owner->name + "' and '" + protocol->name +
                                  "'; define '" + selector + "' in '" + info->name + "' to choose");
                    }
                    else if (info->methods.count(selector) == 0) {
                        info->methods[selector] = declared;
                        info->methodList.push_back(declared);
                    }
                }
                else if (found->accessorField != nullptr && accessorFieldFor(info, declared) == nullptr) {
                    error(info->decl->nameRange, declared->isRequired ? "sema.missingRequiredMessage" : "sema.overrideMismatch",
                          "'" + info->name + "' implements '" + protocol->name + "', and the accessor of the field '" + found->accessorField->name +
                              "' can't be its '" + selector + "': it has another type, a contract or can fail; define '" + selector + "'");
                }
                else if (!sameSignature(found, declared)) {
                    error(found->decl != nullptr ? found->decl->selectorRange : info->decl->nameRange, "sema.overrideMismatch",
                          "'" + selector + "' must match the declaration in protocol '" + protocol->name + "'");
                }
                else if (found->isAsync) {
                    error(found->decl->selectorRange, "sema.invalidAsync",
                          "'" + selector + "' is required by protocol '" + protocol->name + "', whose senders expect its result, not a Task; it can't be @[async]");
                }
                else if (found->isPrivate) {
                    error(found->decl->selectorRange, "sema.privateMessage",
                          "'" + selector + "' is required by protocol '" + protocol->name + "', which anyone can send it through, so it can't be private");
                }
            }
        }

        inheritNoalloc(info);
        addCopyMessage(info);
        if (info->isShareable && info->origin.module == nullptr) {
            checkShareableClass(info);
            auto copy = info->methods.find("copy");
            if (copy != info->methods.end() && copy->second->isCopy && copy->second->owner == info) {
                copy->second->copyShares = unshareableField(info);
            }
        }
        if (auto copy = info->methods.find("copy"); copy != info->methods.end() && copy->second->isCopy && copy->second->owner == info) {
            copy->second->copyDestroys = info->destroyingClass();
        }
        if (info->superclass != nullptr) {
            info->slotSelectors = info->superclass->slotSelectors;
        }
        for (const MessageInfo* message : info->methodList) {
            if (info->slotOf(message->selector) < 0) {
                info->slotSelectors.push_back(message->selector);
            }
        }
        for (const std::string& selector : info->slotSelectors) {
            info->vtable.push_back(info->lookup(selector));
        }
        settleOpen(info);

        auto initializer = std::make_unique<MessageInfo>();
        initializer->selector = "new";
        initializer->owner = info;
        initializer->returnType = info->type;
        initializer->symbolName = "bob." + info->name + ".init";
        initializer->overflow = settings().overflow;
        info->initializer = initializer.get();
        model_.messages.push_back(std::move(initializer));
    }
}

// Field initializers are checked as class-side code (no self) of the
// declaring class; each class's generated `init` runs its own fields' ones.
void Analyzer::checkFieldInitializers(ClassInfo* info)
{
    LookupScope scope(*this, info->origin);
    if (info->initializer == nullptr || info->origin.module != nullptr || !isChecked(info->origin)) {
        return;
    }
    MessageInfo* initializer = info->initializer;
    context_ = FunctionContext{initializer, nullptr, &initializer->locals, false, 0};
    overflow_ = {initializer->overflow};
    scopes_.clear();
    scopeOwners_.clear();
    pushScope();
    for (FieldInfo& field : info->fields) {
        if (field.owner != info || field.initializer == nullptr || field.type == types_.error()) {
            continue;
        }
        const Type* type = check(field.initializer, field.type);
        requireAssignable(field.initializer, type, field.type, "initialize");
    }
    popScope();
}

const FieldInfo* Analyzer::selfField(const std::string& name)
{
    MessageInfo* message = context_.message;
    if (message != nullptr && message->extension != nullptr) {
        return extensionSelfField(message, name);
    }
    if (message == nullptr || !message->isInstance || message->owner == nullptr || message->owner->isProtocol) {
        return nullptr;
    }
    return message->owner->field(name);
}

namespace {

bool isSelfOrSuper(const Node* node)
{
    return node != nullptr && (node->kind == NodeKind::selfExpr || node->kind == NodeKind::superExpr);
}

}

bool Analyzer::canAccessField(const FieldInfo* field, const Node* receiver) const
{
    return canUsePrivate(currentClass(), field->owner, isSelfOrSuper(receiver));
}

bool Analyzer::isReceivingClass(const Node* node) const
{
    const MessageInfo* message = context_.message;
    return (node->kind == NodeKind::selfExpr || node->kind == NodeKind::superExpr) && message != nullptr && !message->isInstance &&
           message->owner != nullptr && message->self != nullptr;
}

bool Analyzer::canSetField(const FieldInfo* field, const Node* holder) const
{
    return (field->isPublic && !field->onlyReadable) || canUsePrivate(currentClass(), field->owner, holder == nullptr || isSelfOrSuper(holder));
}

bool Analyzer::refuseReadOnlyField(const Node* at, const FieldInfo* field, const Node* holder)
{
    if (field == nullptr || !field->onlyReadable || canSetField(field, holder)) {
        return false;
    }
    error(at, "sema.readOnlyField", onlyReadableText(field));
    return true;
}

std::string Analyzer::onlyReadableText(const FieldInfo* field) const
{
    return "'" + field->name + "' is in the 'readable { }' section of '" + field->owner->name + "', so only the code of '" + field->owner->name +
           "' can change it" + privateReach(field->owner);
}

// The rest of the rule, where it's what stopped the code: a subclass, on another object.
std::string Analyzer::privateReach(const ClassInfo* declaring) const
{
    const ClassInfo* current = currentClass();
    return current != nullptr && current->isKindOf(declaring) ? ", and '" + current->name + "' has it only on 'self'" : "";
}

// `info` is the class to look in: the receiver, or its superclass for `super`.
const Type* Analyzer::checkClassSideSend(const Node* send, const Node* receiverNode, const ClassInfo* info, const std::string& selector,
                                         const std::vector<Node*>& arguments, SourceRange selectorRange)
{
    // `self` and `super` are the class the message was sent to: the one it's written in, or one below it.
    const bool toSelf = isReceivingClass(receiverNode);
    const bool isSuper = receiverNode->kind == NodeKind::superExpr;
    const Type* const written = info->type;
    if (info->blankNumber != 0) {
        info = info->superclass;   // it has to work for each class that can fill in the blank
    }
    ClassInfo* receiving = toSelf ? context_.message->owner : const_cast<ClassInfo*>(info);
    // Or the class a value holds, a `Class of: C`: C or one below it.
    const bool toValue = isClassValue(model_.typeOf(receiverNode));
    const bool varies = (toSelf || toValue) && receiving->hasSubclasses();
    const Type* receiverType = toSelf && isSelfType(context_.message->returnType) ? types_.selfOf(receiving->type) : toSelf ? receiving->type : written;
    MessageInfo* target = info->lookupClassSide(selector);
    if (target == nullptr && selector == "interruptEntry:" && !toValue) {
        return checkInterruptEntry(send, info, arguments, false);
    }
    if (target == nullptr) {
        const Type* constructed = toValue && selector == "new" ? nullptr
                                                               : checkConstructor(send, receiving, selector, arguments, selectorRange, toSelf, varies);
        if (constructed != nullptr) {
            if (constructed == types_.error() || (toValue && !checkBuildsBelow(send, receiving, selector, selectorRange))) {
                return types_.error();
            }
            model_.sends[send->id].resultType = receiverType;
            return receiverType;
        }
        if (toValue) {
            return nullptr;
        }
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage", "'" + info->name + "' has no class-side message '" + selector + "'");
        return types_.error();
    }
    if (target->isInterrupt) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.interruptCall",
              "'" + selector + "' is an interrupt handler: the CPU enters it through the IDT, so bob code can't call it; its IDT address is '" +
                  info->name + " interruptEntry: \"" + selector.substr(0, selector.find(':')) + "\"'");
        return types_.error();
    }
    if (target->isPrivate && (currentClass() == nullptr || !currentClass()->isKindOf(target->owner))) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        const std::string& owner = target->owner->name;
        error(selectorRange, "sema.privateMessage",
              "'" + selector + "' is a private class-side message of '" + owner + "'; only the messages of '" + owner + "' can send it");
        return types_.error();
    }
    if (toValue && (target->self == nullptr || !checkSameBelow(receiving, target, selectorRange))) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        if (target->self == nullptr) {
            error(selectorRange, "sema.unknownMessage",
                  "'" + selector + "' is a C function, which subclasses don't inherit, so a '" + typeName(receiving->classValue) +
                      "' doesn't understand it; send it to '" + target->owner->name + "'");
        }
        return types_.error();
    }
    ensureChecked(target);
    noteCall(send, target);
    for (size_t i = 0; i < arguments.size(); ++i) {
        checkArgument(arguments[i], target->params[i]->type);
    }
    if (toSelf && isSuper) {
        context_.message->superSends.push_back(target);
    }
    else if (toSelf) {
        context_.message->selfSends.push_back(selector);
        if (target->self != nullptr) {
            checkReplacements(receiving, target);
        }
    }
    else {
        classSends_.push_back({selectorRange, info, target, toValue});
    }
    const bool usesTable = varies && !isSuper && target->self != nullptr && isOverriddenBelow(receiving, target);
    const Type* result = sentType(send, target, receiverType);
    addSend(send, usesTable ? SendKind::classVtableCall : SendKind::classStaticCall, selector, nullptr, result);
    model_.sends[send->id].target = target;
    model_.sends[send->id].classInfo = receiving;
    model_.sends[send->id].slot = usesTable ? receiving->classSlotOf(selector) : -1;
    return noteFailingSend(send, target, result);
}

// `cls hello`, `cls name: "x"` for a `Class of: C`: what `C hello` would do, in the class it holds.
// Null when C has no such message, so `Class`'s own are looked at.
const Type* Analyzer::checkClassValueSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments,
                                          SourceRange selectorRange)
{
    if (!isClassValue(receiver)) {
        return nullptr;
    }
    const Type* type = canonical(canonical(receiver)->inner);
    if (const MessageInfo* target = extensionMessage(types_.metaOf(type), selector); target != nullptr) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage",
              "'" + selector + "' is a class-side extension message, which subclasses don't inherit, so a '" + typeName(receiver) +
                  "' doesn't understand it; send it to '" + typeName(type) + "'");
        return types_.error();
    }
    return checkClassSideSend(send, sendReceiver(send), type->classInfo, selector, arguments, selectorRange);
}

// Every class a `Class of: C` can hold must understand the message with the same types.
bool Analyzer::checkSameBelow(const ClassInfo* receiving, const MessageInfo* target, SourceRange selectorRange)
{
    std::string other;
    for (const ClassInfo* below : receiving->withSubclasses()) {
        auto own = below->classMethods.find(target->selector);
        if (other.empty() && own != below->classMethods.end() && own->second != target && (own->second->self == nullptr || !sameSignature(own->second, target))) {
            other = below->name;
        }
    }
    if (auto hidden = receiving->hidden.refused.find(target->selector); other.empty() && hidden != receiving->hidden.refused.end() && hidden->second.missing.empty()) {
        other = hidden->second.className;
    }
    if (other.empty()) {
        return true;
    }
    error(selectorRange, "sema.overrideMismatch",
          "'" + target->selector + "' can't be sent to a '" + typeName(receiving->classValue) + "': it can be '" + other + "', whose own '" + target->selector +
              "' has other parameter or result types");
    return false;
}

// And a constructor message must give every field any of them requires.
bool Analyzer::checkBuildsBelow(const Node* send, const ClassInfo* receiving, const std::string& selector, SourceRange selectorRange)
{
    const std::vector<const FieldInfo*>& given = model_.sends[send->id].fields;
    HiddenSubclasses::Refusal refusal;
    for (const ClassInfo* below : receiving->withSubclasses()) {
        if (below->isAbstract()) {
            continue;
        }
        if (std::string missing = missingConstructorFields(below, given); refusal.className.empty() && !missing.empty()) {
            refusal = {below->name, missing};
        }
    }
    if (receiving->openBelow != nullptr && refusal.className.empty() && receiving->hidden.refused.count("*") == 0) {
        error(selectorRange, "sema.missingConstructorArgument",
              "'" + selector + "' can't be sent to a '" + typeName(receiving->classValue) + "': '" + receiving->openBelow->name +
                  "' is @[open], so it can be another module's class with more fields to give; send a class-side message that makes one, or name the class to construct");
        return false;
    }
    if (auto hidden = receiving->hidden.refused.find("*"); refusal.className.empty() && hidden != receiving->hidden.refused.end()) {
        refusal = hidden->second;
    }
    if (refusal.className.empty()) {
        return true;
    }
    reportUnbuildableValue(selectorRange, receiving, selector, refusal);
    return false;
}

void Analyzer::reportUnbuildableValue(SourceRange selectorRange, const ClassInfo* receiving, const std::string& selector, const HiddenSubclasses::Refusal& refusal)
{
    if (std::isdigit(static_cast<unsigned char>(refusal.missing.front())) != 0) {
        error(selectorRange, "sema.unsupported",
              "'" + selector + "' can't be sent to a '" + typeName(receiving->classValue) + "': it can be '" + refusal.className + "', which has " +
                  refusal.missing + ", and a constructor message reaches " + std::to_string(kMaxConstructorFields));
        return;
    }
    error(selectorRange, "sema.missingConstructorArgument",
          "'" + selector + "' can't be sent to a '" + typeName(receiving->classValue) + "': it can be '" + refusal.className + "', and '" + selector +
              "' doesn't give '" + refusal.missing + "', which has no default; give it one, make it optional, or name the class to construct");
}

// Chooses the dispatch tier for an instance send: a direct call when the closed
// class hierarchy has one implementation, a vtable call when it's overridden,
// bob_msgSend when the receiver's static type is a protocol.
const Type* Analyzer::checkInstanceSend(const Node* send, const Node* receiverNode, const Type* receiver, const std::string& selector,
                                        const std::vector<Node*>& arguments, SourceRange selectorRange)
{
    bool isSuper = receiverNode->kind == NodeKind::superExpr;
    if (isSuper) {
        ClassInfo* current = currentClass();
        const bool ofClass = isReceivingClass(receiverNode);
        if (current == nullptr || (!context_.message->isInstance && !ofClass) || current->superclass == nullptr) {
            error(receiverNode, "sema.invalidSuper", "'super' needs a message of a class with a superclass");
            return types_.error();
        }
        if (ofClass) {
            if (current->hasSubclasses()) {
                model_.localRefs[receiverNode->id] = lookupLocal("self");
            }
            remember(receiverNode, types_.metaOf(current->superclass->type));
            return checkClassSideSend(send, receiverNode, current->superclass, selector, arguments, selectorRange);
        }
        lookupLocal("self");
        receiver = current->superclass->type;
        remember(receiverNode, receiver);
    }
    if (receiver == types_.error()) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        return types_.error();
    }
    if (isOptional(receiver)) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.optionalReceiver",
              "the receiver is a '" + receiver->name + "' and may be nil; unwrap it first with 'ifNotNil: { [value] ... }'");
        return types_.error();
    }

    ClassInfo* info = receiver->classInfo;
    MessageInfo* target = info->lookup(selector);
    if (target == nullptr && selector == "interruptEntry:" && !info->isProtocol) {
        return checkInterruptEntry(send, info, arguments, true);
    }
    if (target != nullptr && target->isInterrupt) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.interruptCall",
              "'" + selector + "' is an interrupt handler: the CPU enters it through the IDT, so bob code can't call it; bind this object and get "
              "its IDT address with 'interruptEntry: \"" + selector.substr(0, selector.find(':')) + "\"'");
        return types_.error();
    }
    // Unless a subclass replaces it, an accessor is a plain load or store.
    if (target != nullptr && target->accessorField != nullptr) {
        refuseWindowsOnly(selectorRange, target->accessorField);
        const bool fromOutside = isSetterSelector(selector) && info->isShareable && !insideShareable(receiverNode, info);
        if (isSuper || fromOutside || !isOverriddenBelow(info, target)) {
            target = nullptr;
        }
    }
    if (target == nullptr) {
        if (arguments.size() == 1 && selector.back() == ':' && selector.find(':') == selector.size() - 1) {
            std::string name = selector.substr(0, selector.size() - 1);
            const FieldInfo* named = info->isProtocol ? nullptr : info->field(name);
            if (info->lookup(name + ":=") != nullptr || (named != nullptr && canSetField(named, receiverNode))) {
                reportSetterSyntax(selectorRange, name);
                return checkInstanceSend(send, receiverNode, receiver, name + ":=", arguments, selectorRange);
            }
        }
        const FieldInfo* field = nullptr;
        bool setter = isSetterSelector(selector) && arguments.size() == 1;
        std::string fieldName = setter ? setterField(selector) : selector;
        if (!info->isProtocol && (arguments.empty() || setter)) {
            field = info->field(fieldName);
        }
        if (field != nullptr && (field->isPublic || canAccessField(field, receiverNode))) {
            bool outside = info->isShareable && !insideShareable(receiverNode, info);
            checkMutexUse(send, field);
            refuseWindowsOnly(selectorRange, field);
            if (setter) {
                checkArgument(arguments[0], field->type);
                if (field->onlyReadable && !canSetField(field, receiverNode)) {
                    error(selectorRange, "sema.readOnlyField", onlyReadableText(field));
                    return types_.error();
                }
                checkAtomicUpdate(arguments[0], field);
                if (outside) {
                    error(selectorRange, "sema.readOnlyField",
                          "'" + info->name + "' is @[shareable], so its fields are read-only from outside; change '" + fieldName +
                              "' in a message of '" + info->name + "', so the read and the write happen in one turn");
                    return types_.error();
                }
            }
            addSend(send, setter ? SendKind::fieldSet : SendKind::fieldGet, selector, receiver, setter ? types_.voidType() : field->type);
            model_.sends[send->id].field = field;
            model_.sends[send->id].classInfo = info;
            model_.sends[send->id].takesTurn = outside;
            return setter ? types_.voidType() : field->type;
        }
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        if (field != nullptr) {
            error(selectorRange, "sema.privateField", "'" + fieldName + "' is a private field of '" + field->owner->name + "'" + privateReach(field->owner));
        }
        else if (setter) {
            error(selectorRange, "sema.unknownMessage", "'" + info->name + "' has no setter '" + fieldName + " :=' and no public field '" + fieldName + "'");
        }
        else if (selector == "destroy" && info->destroyingClass() != nullptr) {
            error(selectorRange, "sema.destroyNotSendable",
                  "'destroy' runs by itself when the last owner lets go; nothing sends it. To release a resource early, give the class a "
                  "message that does it (such as 'close'), and have 'destroy' skip what's already released");
        }
        else {
            error(selectorRange, "sema.unknownMessage", "'" + info->name + "' doesn't understand '" + selector + "'" +
                      (info->blankNumber != 0 ? "; every '" + info->superclass->name + "' has only what that has; if this needs more, list it in 'requires " +
                                                    info->name + ": " + info->superclass->name + " { … }'" : ""));
        }
        return types_.error();
    }
    if (!target->isInstance) {
        error(selectorRange, "sema.unknownMessage", "'" + selector + "' is a class-side message; send it to '" + info->name + "'");
        return types_.error();
    }
    if (target->isPrivate && !canSendPrivate(currentClass(), target, info, isSelfOrSuper(receiverNode))) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        const std::string& owner = target->owner->name;
        const bool turns = info->isShareable && currentClass() != nullptr && currentClass()->isKindOf(target->owner);
        error(selectorRange, "sema.privateMessage",
              "'" + selector + "' is a private message of '" + owner + "'; " +
                  (turns ? "'" + owner + "' is @[shareable], so another task may be inside the object, and only 'self' can be sent it"
                         : "only the messages of '" + owner + "' can send it" + privateReach(target->owner)));
        return types_.error();
    }
    ensureChecked(target);
    noteCall(send, target);
    for (size_t i = 0; i < arguments.size(); ++i) {
        checkArgument(arguments[i], target->params[i]->type);
    }

    SendKind kind = SendKind::directMethodCall;
    int slot = -1;
    if (isSuper) {
        kind = SendKind::superCall;
        if (target->isRequired) {
            error(selectorRange, "sema.unknownMessage", "the superclass only declares '" + selector + "'; it has no implementation");
        }
    }
    else if (info->isProtocol) {
        kind = SendKind::dynamicSend;
        slot = info->witnessSlotOf(selector);
    }
    else {
        if (isOverriddenBelow(info, target)) {
            kind = SendKind::vtableCall;
            slot = info->slotOf(selector);
        }
    }
    if (target->isCopy && info->isShareable) {
        checkShareableCopy(selectorRange, info);
    }
    if (const ClassInfo* destroying = target->isCopy ? info->destroyingClass() : nullptr) {
        error(selectorRange, "sema.noCopy",
              "'" + info->name + "' can't be copied: '" + destroying->name +
                  "' has a 'destroy', and two copies would both release what it holds; declare a 'copy' message that "
                  "makes a real duplicate, or share the one object");
    }
    // Queued on the receiver's work item; `Interrupts runDeferred` runs it later.
    if (target->isDeferred) {
        addSend(send, SendKind::deferredSend, selector, receiver, types_.voidType());
        model_.sends[send->id].target = target;
        model_.sends[send->id].classInfo = info;
        model_.sends[send->id].field = info->field("deferred " + selector);
        return types_.voidType();
    }
    const Type* result = sentType(send, target);
    addSend(send, kind, selector, receiver, result);
    model_.sends[send->id].target = target;
    model_.sends[send->id].classInfo = info;
    model_.sends[send->id].slot = slot;
    model_.sends[send->id].takesTurn = info->isShareable && !insideShareable(receiverNode, info);
    return noteFailingSend(send, target, result);
}

const Type* Analyzer::checkReferenceComparison(const BinarySend* send, const Type* left)
{
    const Type* right = check(send->argument, nullptr);
    if (left == types_.error() || right == types_.error()) {
        return types_.error();
    }
    bool leftNil = left->kind == TypeKind::nilType;
    bool rightNil = right->kind == TypeKind::nilType;
    if (leftNil && rightNil) {
        error(send, "sema.typeMismatch", "can't compare nil with nil");
        return types_.error();
    }
    if ((leftNil && !isOptional(right)) || (rightNil && !isOptional(left))) {
        const Type* other = leftNil ? right : left;
        error(send, "sema.typeMismatch", "a '" + typeName(other) + "' is never nil; only optionals can be compared with nil");
        return types_.error();
    }
    // Only references and pointers compare by identity; other optionals are compared with nil.
    auto byIdentity = [](const Type* type) { return isReference(type) || isNonNullWord(type) || isWordOptional(type); };
    bool identity = (byIdentity(left) || leftNil) && (byIdentity(right) || rightNil);
    bool compatible = canWiden(left, right) || canWiden(right, left) || leftNil || rightNil;
    if (!compatible || (!identity && !leftNil && !rightNil)) {
        error(send, "sema.typeMismatch",
              identity || !compatible ? "can't compare '" + typeName(left) + "' with '" + typeName(right) + "'"
                                      : "an optional can only be compared with nil; unwrap it with 'ifNotNil: { [value] ... }' first");
        return types_.error();
    }
    bool valueOptional = isValueOptional(left) || isValueOptional(right);
    addSend(send, valueOptional ? SendKind::optionalCompare : SendKind::referenceCompare, send->selector,
            leftNil ? right : left, types_.boolType());
    return types_.boolType();
}

namespace {

// A node's source range with one pair of parentheses around it, when it has them.
SourceRange withParentheses(std::string_view text, const Node* node)
{
    uint32_t open = node->range.begin;
    uint32_t close = node->range.end;
    if (node->parenthesized) {
        while (open > 0 && text[open - 1] != '(') {
            --open;
        }
        --open;
        while (close < text.size() && text[close] != ')') {
            ++close;
        }
        ++close;
    }
    return {open, close};
}

bool blankText(std::string_view text, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; ++i) {
        if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') {
            return false;
        }
    }
    return true;
}

// A block literal's `[a, b]`: the range from just after `{` to just after `]`, and the
// text inside the brackets. Empty when it has no parameters.
struct ParamList {
    SourceRange range{};
    std::string inside;
    bool found = false;
};

ParamList paramList(std::string_view text, const BlockLiteral* literal)
{
    ParamList list;
    if (literal->params.empty()) {
        return list;
    }
    uint32_t open = literal->range.begin;
    while (open < text.size() && text[open] != '[') {
        ++open;
    }
    uint32_t close = literal->params.back()->range.end;
    while (close < text.size() && text[close] != ']') {
        ++close;
    }
    if (open >= text.size() || close >= text.size() || text[literal->range.begin] != '{') {
        return list;
    }
    list.range = {literal->range.begin + 1, close + 1};
    std::string_view inside = text.substr(open + 1, close - open - 1);
    while (!inside.empty() && inside.front() == ' ') {
        inside.remove_prefix(1);
    }
    while (!inside.empty() && inside.back() == ' ') {
        inside.remove_suffix(1);
    }
    list.inside = std::string(inside);
    list.found = true;
    return list;
}

} // namespace

// `x ifNotNil: { [v] ... }`, `ifNil:`, and the two-branch forms, inlined. The
// two-branch forms produce a value when both blocks end in expressions of a
// common type: `n := (d at: "k") ifNil: { 0 } ifNotNil: { [v] v }`.
const Type* Analyzer::checkInlinedIfNil(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    std::vector<std::string> parts = selectorParts(send->selector);
    if (parts.size() == 1 && parts[0] == "ifNil:" && nodeCast<BlockLiteral>(send->arguments[0]) == nullptr) {
        return checkOptionalOr(send, receiver);
    }
    bool statement = statementExpression_ == send;
    std::vector<const Type*> values;
    for (size_t i = 0; i < parts.size(); ++i) {
        auto literal = nodeCast<BlockLiteral>(send->arguments[i]);
        bool notNil = parts[i] == "ifNotNil:";
        size_t wanted = notNil ? 1 : 0;
        if (literal == nullptr || literal->params.size() != wanted) {
            check(send->arguments[i], nullptr);
            error(send->arguments[i], "sema.inlinedNeedsBlock",
                  notNil ? "'ifNotNil:' needs a block literal with one parameter, such as '{ [value] ... }'"
                         : "'ifNil:' needs a block literal without parameters");
            values.push_back(types_.error());
            continue;
        }
        BlockInfo* info = newBlockInfo(literal, true);
        pushScope(&literal->statements);
        if (notNil) {
            auto param = static_cast<const BlockParam*>(literal->params[0]);
            const Type* declared = param->type != nullptr ? resolveType(param->type) : nullptr;
            if (declared != nullptr && canonical(declared) != canonical(receiver->inner) && declared != types_.error()) {
                error(param, "sema.typeMismatch", "the unwrapped value is a '" + typeName(receiver->inner) + "'");
            }
            LocalInfo* local = declareLocal(param->name, receiver->inner, param, param->range);
            local->readOnly = true;
            info->params.push_back(local);
            model_.localRefs[param->id] = local;
        }
        // Both blocks of a two-block send whose value is used give it; otherwise neither has a result.
        bool gives = parts.size() == 2 && !statement;
        const Type* declared = gives ? (expected != nullptr && expected != types_.voidType() && isValueType(expected) ? expected : nullptr)
                                   : types_.voidType();
        const Type* value =
            checkInlinedBlock(literal, declared, gives, expected, {literal, send, InlinedKind::ifNil, statement, false, nullptr});
        popScope();
        remember(literal, value);
        values.push_back(value);
    }
    const Type* result = types_.voidType();
    if (values.size() == 2 && !statement) {
        if (values[0] == types_.error() || values[1] == types_.error()) {
            result = types_.error();
        }
        else if (const Type* common = commonType(values[0], values[1])) {
            result = common;
            noteExecutorLoss(send, values[0], common);
            noteExecutorLoss(send, values[1], common);
        }
        else {
            error(send, "sema.typeMismatch",
                  "the blocks give '" + typeName(values[0]) + "' and '" + typeName(values[1]) + "', which have no common type");
            result = types_.error();
        }
    }
    flushPendingLeaves(send);
    addSend(send, SendKind::inlineIfNil, send->selector, receiver, result);
    return result;
}

bool Analyzer::checkInlinedEach(const KeywordSend* send, const Node* argument, const char* selector, const Type* elementType, bool forFix)
{
    auto literal = nodeCast<BlockLiteral>(argument);
    if (literal == nullptr || literal->params.size() != 1) {
        check(argument, nullptr);
        error(argument, "sema.inlinedNeedsBlock", std::string("'") + selector + "' needs a block literal with one parameter, such as '{ [each] ... }'");
        return false;
    }
    auto param = static_cast<const BlockParam*>(literal->params[0]);
    const Type* type = elementType;
    if (param->type != nullptr) {
        const Type* declared = resolveType(param->type);
        if (declared != types_.error() && requireAssignable(param, elementType, declared, "iterate")) {
            type = declared;
        }
    }
    BlockInfo* info = newBlockInfo(literal, true);
    pushScope(&literal->statements);
    LocalInfo* local = declareLocal(param->name, type, param, param->range);
    local->readOnly = true;
    info->params.push_back(local);
    model_.localRefs[param->id] = local;
    bool statement = statementExpression_ == send;
    checkInlinedBlock(literal, types_.voidType(), false, nullptr, {literal, send, InlinedKind::loop, statement, forFix, nullptr});
    popScope();
    remember(literal, types_.voidType());
    return true;
}

void Analyzer::declareProgramMessages(const ExtendsDecl* decl)
{
    for (const Node* protocol : decl->protocols) {
        unsupported(protocol, "protocols", "phase 4");
    }
    for (const Node* member : decl->members) {
        if (auto message = nodeCast<MessageDecl>(member)) {
            declareMessage(message);
        }
    }
}

void Analyzer::declareMessage(const MessageDecl* decl)
{
    bool isExtern = hasAttribute(decl, "extern");
    bool platformHook = unitProgram_ == &model_.platform;
    if (refuseReserved(decl)) {
        return;
    }
    if (hasAttribute(decl, "interrupt")) {
        error(decl->selectorRange, "sema.invalidInterrupt", "an interrupt handler is a message of a class (its objects', or @[static]), not of the program");
        return;
    }
    if (platformHook && (isExtern || hasAttribute(decl, "compiletime"))) {
        error(decl->selectorRange, "sema.invalidPlatform",
              std::string("a Platform hook is called by the runtime; it can't be ") + (isExtern ? "a C function" : "compile-time code"));
        return;
    }
    if (decl->body == nullptr && !importing() && !isExtern) {
        error(decl->selectorRange, "sema.missingBody",
              "'" + decl->selector + "' needs a body; only protocols and C functions (@[extern: \"C\"]) declare messages without one");
    }
    if (unitProgram_->bySelector.count(decl->selector) != 0) {
        error(decl->selectorRange, "sema.redeclared", "'" + decl->selector + "' is already declared on '" + unitProgram_->name + "'");
        return;
    }

    auto message = std::make_unique<MessageInfo>();
    message->selector = decl->selector;
    message->decl = decl;
    message->symbolName = "bob." + unitProgram_->name + "." + decl->selector;
    message->overflow = overflowFrom(decl, unitOverflow_, {"overflow", "override", "mutating", "compiletime", "keeps", "holds", "extern", "symbol", "strings", "variadic", "async", "runsOn", "fails", "abiFails",
                                                                          "contracts", "noalloc", "allocates"});
    refuseMutating(decl);
    refuseOverride(decl, "a unit's own messages have no superclass");
    message->compileTimeOnly = hasAttribute(decl, "compiletime");
    message->isMain = !importing() && !platformHook && (decl->selector == "main"|| decl->selector == "main:" || decl->selector == "main:reflector:");
    message->origin = currentOrigin();

    for (const Node* node : decl->params) {
        auto param = static_cast<const MessageParam*>(node);
        allowReflector_ = message->isMain;
        const Type* type = resolveType(param->type);
        allowReflector_ = false;
        if (type->kind == TypeKind::blockToInfer) {
            type = types_.pendingBlock();
        }
        bool mainArgs = message->isMain && type->kind == TypeKind::array && type->pending;
        if (mainArgs) {
            type = types_.arrayOf(types_.string());
        }
        else if (type->pending && isDynamicContainer(type)) {
            error(param->type, "sema.cannotInferElement",
                  "write the element type of parameter '" + param->name + "', such as '(" + param->name + ": " + type->name +
                      (type->kind == TypeKind::hashtable ? " keys: K values: V)'" : " of: T)'") +
                      "; specialising messages per element type is planned");
            type = types_.error();
        }
        if (!mainArgs) {
            requireValueType(param->type, type);
        }
        auto local = std::make_unique<LocalInfo>();
        local->name = param->name;
        local->type = type;
        local->decl = param;
        local->nameRange = param->nameRange;
        local->isParameter = true;
        local->readOnly = true;
        local->index = static_cast<uint32_t>(message->locals.size());
        message->params.push_back(local.get());
        message->locals.push_back(local.get());
        model_.localRefs[param->id] = local.get();
        model_.locals.push_back(std::move(local));
    }

    message->returnType = decl->returnType != nullptr ? resolveType(decl->returnType) : types_.voidType();
    if (decl->returnType != nullptr) {
        requireValueType(decl->returnType, message->returnType);
        if (rejectBareBlock(decl->returnType, message->returnType, "a message's return type")) {
            message->returnType = types_.error();
        }
    }

    applyExtern(message.get(), decl);
    if (message->isMain && message->externC) {
        error(decl->selectorRange, "sema.invalidExtern", "'main' is called by the runtime, not from C; export another message instead");
    }
    if (message->isMain) {
        if (message->returnType != types_.int32()) {
            error(decl->selectorRange, "sema.invalidMain", "'main' must return int32 ('-> int32'), the process exit code");
        }
        auto isArgs = [&](size_t i) {
            return message->params[i]->type == types_.arrayOf(types_.string()) && message->params[i]->type->kind == TypeKind::array;
        };
        auto isReflector = [&](size_t i) { return message->params[i]->type->kind == TypeKind::reflector; };
        if (decl->selector == "main:" && !isArgs(0) && !isReflector(0)) {
            error(decl->params[0]->range, "sema.invalidMain", "the parameter of 'main:' must be 'args:array' or 'r:Reflector'");
        }
        if (decl->selector == "main:reflector:" && (!isArgs(0) || !isReflector(1))) {
            error(decl->range, "sema.invalidMain", "'main:reflector:' takes 'args:array' and 'r:Reflector'");
        }
        for (size_t i = 0; i < message->params.size(); ++i) {
            mainHasReflector_ = mainHasReflector_ || isReflector(i);
        }
        model_.program.main = message.get();
    }

    applyAsync(message.get(), decl);
    applyRunsOn(message.get(), decl);
    applyNoalloc(message.get(), decl, unitNoalloc_ && !importing());
    if (platformHook) {
        // The runtime calls hooks from inside its allocator and its traps.
        if (hasAttribute(decl, "allocates")) {
            error(decl->selectorRange, "sema.invalidPlatform", "a Platform hook is always @[noalloc]: the runtime calls it from inside its allocator");
        }
        message->noalloc = true;
    }
    if (importing()) {
        applyInterfaceAttributes(message.get(), decl);
    }
    applyFailsAttribute(message.get(), decl);
    unitProgram_->bySelector[message->selector] = message.get();
    unitProgram_->messages.push_back(message.get());
    model_.messages.push_back(std::move(message));
}

const Type* Analyzer::resolveType(const Node* node)
{
    if (node == nullptr) {
        return types_.voidType();
    }
    const Type* type = limitTypeName(node, resolveTypeNode(node));
    if (node->id != 0) {
        model_.typeNodes[node->id] = type;
    }
    return type;
}

const Type* Analyzer::resolveTypeNode(const Node* node)
{
    if (auto name = nodeCast<TypeName>(node)) {
        if (const GenericType* generic = sameBlock(name->name)) {
            copyType(name, *generic, lookupCopy_->arguments);   // may be needed before fillInUses gets here
        }
        Declaration declared = lookupName(name->name, name->range);
        if (const Type* builtin = declared ? nullptr : types_.builtin(name->name)) {
            // The bare container names infer their element types from first use.
            if ((isDynamicContainer(builtin) || builtin->kind == TypeKind::set) && builtin->inner == nullptr) {
                return types_.pendingContainer(builtin->kind);
            }
            if (builtin->kind == TypeKind::reflector && !allowReflector_) {
                error(node, "sema.invalidReflector",
                      "'Reflector' is only the type of main's parameter: 'msg main: (args: array) reflector: (r: Reflector) -> int32'");
                return types_.error();
            }
            return builtin;
        }
        if (!declared) {
            ensureBuiltinType(name->name, name);
            declared = lookupName(name->name);
        }
        noteName(name, declared);
        if (declared.record != nullptr) {
            return declared.record->type;
        }
        if (declared.classInfo != nullptr) {
            return declared.classInfo->type;
        }
        if (declared.enumInfo != nullptr) {
            resolveEnum(declared.enumInfo);
            return declared.enumInfo->type;
        }
        if (declared.named != nullptr) {
            return resolveNamedType(declared.named);
        }
        if (declared.generic != nullptr) {
            reportBareGeneric(node, *declared.generic);
            return types_.error();
        }
        if (declared.constant != nullptr) {
            error(node, "sema.unknownType", "'" + name->name + "' is a constant, not a type");
            return types_.error();
        }
        if (declared.threadLocal != nullptr) {
            error(node, "sema.unknownType", "'" + name->name + "' is a variable, not a type");
            return types_.error();
        }
        if (declared.executor != nullptr) {
            error(node, "sema.unknownType", "'" + name->name + "' is an executor, not a type");
            return types_.error();
        }
        if (name->name == "Self") {
            if (selfResult_ != nullptr) {
                return types_.selfOf(selfResult_->type);
            }
            error(node, "sema.invalidSelf",
                  "'Self' is only the result ('-> Self' or '-> Self?') of a class-side message of a class: an object of the class it was sent to");
            return types_.error();
        }
        if (name->name == "Task") {
            return types_.taskOf(types_.voidType());
        }
        if (name->name == "Target") {
            return types_.target();
        }
        if (name->name == "InterruptFrame") {
            return interruptFrameType();
        }
        if (name->name == "ContractFailure") {
            return contractFailureType();
        }
        if (name->name == "ContractPart") {
            contractFailureType();
            return model_.contractPartEnum->type;
        }
        if (name->name == "TraceStep") {
            return traceStepType();
        }
        if (name->name == "TraceKind") {
            traceStepType();
            return model_.traceKindEnum->type;
        }
        error(node, "sema.unknownType", "unknown type '" + name->name + "'");
        return types_.error();
    }
    if (auto optional = nodeCast<OptionalType>(node)) {
        const Type* inner = resolveType(optional->inner);
        if (inner == types_.error()) {
            return inner;
        }
        // `T?` where the program filled in `T` with an optional: nil inside nil can't be told apart.
        if (isOptional(inner) && namesBlank(optional->inner)) {
            return inner;
        }
        if (isOptional(inner) || !isValueType(inner) || inner->pending) {
            error(node, "sema.invalidOptional", "'" + typeName(inner) + "' can't be made optional");
            return types_.error();
        }
        return types_.optionalOf(inner);
    }
    if (auto block = nodeCast<BlockType>(node)) {
        return resolveBlockType(block);
    }
    if (auto message = nodeCast<TypeMessage>(node)) {
        auto receiver = nodeCast<TypeName>(message->receiver);
        if (receiver != nullptr && receiver->name == "block") {
            error(message, "sema.invalidBlockType",
                  "block types are written in braces: 'block { int32, int32 -> bool }' (parameters, then the result after '->')");
            return types_.error();
        }
        return resolveTypeMessage(message, "");
    }
    if (auto tuple = nodeCast<TupleType>(node)) {
        return resolveTupleType(tuple);
    }
    error(node, "sema.expectedType", "expected a type");
    return types_.error();
}

// `tuple [int32, string]`, `tuple [count: int32, name: string]` (design §3.6, D1).
const Type* Analyzer::resolveTupleType(const TupleType* tuple)
{
    std::vector<TupleElement> elements;
    bool failed = false;
    for (size_t i = 0; i < tuple->elements.size(); ++i) {
        auto element = static_cast<const TupleTypeElement*>(tuple->elements[i]);
        if (element->name.empty() != static_cast<const TupleTypeElement*>(tuple->elements[0])->name.empty()) {
            error(element, "sema.invalidTuple", "a tuple's elements are all named or all unnamed: 'tuple [count: int32, name: string]' or 'tuple [int32, string]'");
            failed = true;
            continue;
        }
        for (size_t j = 0; j < i; ++j) {
            if (!element->name.empty() && static_cast<const TupleTypeElement*>(tuple->elements[j])->name == element->name) {
                error(element, "sema.invalidTuple", "the tuple already has an element named '" + element->name + "'");
                failed = true;
            }
        }
        const Type* type = resolveType(element->type);
        if (!checkTupleElementType(element->type, type)) {
            failed = true;
        }
        elements.push_back({element->name, type});
    }
    return failed ? types_.error() : types_.tupleOf(elements);
}

bool Analyzer::checkTupleElementType(const Node* at, const Type* type)
{
    if (type == types_.error()) {
        return false;
    }
    if (!isValueType(type) || type->kind == TypeKind::reflector || type->kind == TypeKind::voidType) {
        error(at, "sema.invalidElementType", "'" + typeName(type) + "' can't be a tuple element");
        return false;
    }
    if (rejectBareBlock(at, type, "a tuple element")) {
        return false;
    }
    if (type->pending) {
        error(at, "sema.invalidElementType", "a tuple element's container needs its element type written, such as 'array of: int32'");
        return false;
    }
    return true;
}

// `{ T1, T2 [R] }`, `{ T }` (no result), `{ [R] }` (no parameters), `{ }`.
const Type* Analyzer::resolveBlockType(const BlockType* block)
{
    std::vector<const Type*> params;
    const Type* result = block->result != nullptr ? resolveType(block->result) : types_.voidType();
    for (const Node* node : block->params) {
        params.push_back(resolveType(node));
    }
    for (const Type* param : params) {
        if (param == types_.error()) {
            return types_.error();
        }
        if (!isValueType(param)) {
            error(block, "sema.invalidBlockType", "block parameters need value types, not '" + typeName(param) + "'");
            return types_.error();
        }
    }
    if (result == types_.error()) {
        return types_.error();
    }
    if (block->cFunction) {
        if (!block->attributes.empty()) {
            error(block->attributes.front(), "sema.invalidAttribute", "a C function type takes no attributes");
        }
        if (!block->labels.empty()) {
            error(block->labelRanges.front(), "sema.blockLabel", "a C function's parameters have no labels; write just the types");
            return types_.error();
        }
        for (size_t i = 0; i < params.size(); ++i) {
            if (!isCType(params[i])) {
                error(block->params[i], "sema.notCType", "a C function takes C types, not '" + typeName(params[i]) + "'" + cTypeHint(params[i]));
                return types_.error();
            }
        }
        if (result->kind != TypeKind::voidType && !isCType(result)) {
            error(block->result, "sema.notCType", "a C function returns a C type, not '" + typeName(result) + "'" + cTypeHint(result));
            return types_.error();
        }
        noteCType(block->result, result);
        for (size_t i = 0; i < params.size(); ++i) {
            noteCType(block->params[i], params[i]);
        }
        return types_.cFunction(std::move(params), result);
    }
    bool noalloc = false;
    for (const Attribute* attribute : block->attributes) {
        if (attribute->name == "noalloc" && attribute->value == nullptr) {
            noalloc = true;
        }
        else {
            error(attribute, "sema.invalidAttribute", "a block type takes only '@[noalloc]'");
        }
    }
    for (size_t i = 0; i < block->labels.size(); ++i) {
        // `run` (and `run:` for one parameter) is how every block runs; a label can't take it.
        if (block->labels[i] == "run") {
            error(block->labelRanges[i], "sema.blockLabel", "'run' can't label a block parameter: it's the message every block runs with");
            return types_.error();
        }
        for (size_t j = 0; j < i; ++j) {
            if (block->labels[j] == block->labels[i]) {
                error(block->labelRanges[i], "sema.blockLabel", "the block type already has a parameter labelled '" + block->labels[i] + "'");
                return types_.error();
            }
        }
    }
    return types_.block(std::move(params), result, noalloc, block->labels);
}

std::string Analyzer::cTypeHint(const Type* type) const
{
    type = canonical(type);
    if (isSlice(type)) {
        return "; pass the slice's pointer and count separately";
    }
    if (isTuple(type)) {
        return "; C has no tuples, so declare a record for it";
    }
    if (isString(type) || isDynamicContainer(type) || isReference(type) || isBlock(type)) {
        return "; reference-counted values can't cross to C";
    }
    if (isOptional(type)) {
        return "; only pointers and C functions can be optional at a C boundary (nil is 0)";
    }
    return "";
}

// `@[extern: "C"]` (design §6.6): a message without a body imports the C
// function named by its first keyword (or `@[symbol: "…"]`); one with a body
// is also exported under that name. Either way it's class-side and only C
// types cross. Returns false when the declaration was rejected.
bool Analyzer::applyExtern(MessageInfo* message, const MessageDecl* decl)
{
    const Attribute* externAttribute = nullptr;
    const Attribute* symbolAttribute = nullptr;
    const Attribute* stringsAttribute = nullptr;
    const Attribute* variadicAttribute = nullptr;
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "extern") {
            externAttribute = attribute;
        }
        else if (attribute->name == "symbol") {
            symbolAttribute = attribute;
        }
        else if (attribute->name == "strings") {
            stringsAttribute = attribute;
        }
        else if (attribute->name == "variadic") {
            variadicAttribute = attribute;
        }
    }
    if (externAttribute == nullptr) {
        if (symbolAttribute != nullptr) {
            error(symbolAttribute, "sema.invalidAttribute", "'@[symbol: …]' names a C function, so it goes with '@[extern: \"C\"]'");
        }
        if (stringsAttribute != nullptr) {
            error(stringsAttribute, "sema.invalidAttribute", "'@[strings: …]' says how strings reach a C function, so it goes with '@[extern: \"C\"]'");
        }
        if (variadicAttribute != nullptr) {
            error(variadicAttribute, "sema.invalidAttribute", "'@[variadic: n]' describes a C function, so it goes with '@[extern: \"C\"]'");
        }
        return true;
    }
    if (variadicAttribute != nullptr) {
        auto count = nodeCast<IntegerLiteral>(variadicAttribute->value);
        if (decl->body != nullptr) {
            error(variadicAttribute, "sema.invalidAttribute",
                  "'@[variadic: n]' declares how bob calls a C variadic function; a bob message with a body can't take variadic arguments");
            return false;
        }
        if (count == nullptr || count->negative || count->value > message->params.size()) {
            error(variadicAttribute, "sema.invalidAttribute",
                  "'@[variadic: n]' takes how many parameters are C's fixed ones, from 0 to " + std::to_string(message->params.size()) +
                      " here; the ones after them are passed as variadic arguments");
            return false;
        }
        message->cVariadicFixed = static_cast<int>(count->value);
    }
    if (stringsAttribute != nullptr) {
        auto encoding = nodeCast<Identifier>(stringsAttribute->value);
        if (encoding == nullptr || (encoding->name != "utf8" && encoding->name != "utf16")) {
            error(stringsAttribute, "sema.invalidAttribute", "'@[strings: …]' takes the encoding C expects: 'utf8' or 'utf16'");
            return false;
        }
        message->cStringsUtf16 = encoding->name == "utf16";
    }
    auto convention = nodeCast<StringLiteral>(externAttribute->value);
    if (convention == nullptr || convention->value != "C") {
        error(externAttribute, "sema.invalidAttribute", "'@[extern: …]' takes the calling convention \"C\"");
        return false;
    }
    std::string symbol = decl->selector.substr(0, decl->selector.find(':'));
    if (symbolAttribute != nullptr) {
        auto name = nodeCast<StringLiteral>(symbolAttribute->value);
        if (name == nullptr || name->value.empty()) {
            error(symbolAttribute, "sema.invalidAttribute", "'@[symbol: …]' takes the C name as a string, as in '@[symbol: \"GetTickCount64\"]'");
            return false;
        }
        symbol = name->value;
    }
    if (decl->messageKind == MessageKind::binary) {
        error(decl->selectorRange, "sema.invalidExtern", "a C function is named by a word, not an operator");
        return false;
    }
    if (message->owner != nullptr && message->owner->isProtocol) {
        error(decl->selectorRange, "sema.invalidExtern", "a protocol can't declare C functions; declare them in a class or on the program");
        return false;
    }
    if (message->compileTimeOnly) {
        error(decl->selectorRange, "sema.invalidExtern", "compile-time code can't call C functions");
        return false;
    }
    bool valid = true;
    for (size_t i = 0; i < message->params.size(); ++i) {
        const Type* type = message->params[i]->type;
        // An import converts a string at the call; an export would have to make one from C's.
        bool cString = isString(type) || (isOptional(type) && isString(type->inner));
        if (cString && decl->body != nullptr) {
            error(static_cast<const MessageParam*>(decl->params[i])->type, "sema.notCType",
                  "'" + message->params[i]->name + "' is a string, and only a C function bob calls takes strings; an exported one takes " +
                      "'[pointer to: uint8]?' (or uint16) and makes a string with 'string fromCString:' or 'fromCString:count:' ('fromUtf16:')");
            valid = false;
            continue;
        }
        if (type != types_.error() && !cString && !isCType(type)) {
            error(static_cast<const MessageParam*>(decl->params[i])->type, "sema.notCType",
                  "'" + message->params[i]->name + "' crosses to C, so it needs a C type, not '" + typeName(type) + "'" + cTypeHint(type));
            valid = false;
        }
        else if (type != types_.error() && !cString) {
            const CPlace place = message->cVariadicFixed < 0 ? CPlace::ordinary : i < static_cast<size_t>(message->cVariadicFixed) ? CPlace::named : CPlace::variadic;
            noteCType(static_cast<const MessageParam*>(decl->params[i])->type, type, place);
        }
    }
    const Type* result = message->returnType;
    if (result != types_.error() && result->kind != TypeKind::voidType && !isCType(result)) {
        error(decl->returnType, "sema.notCType", "a C function returns a C type, not '" + typeName(result) + "'" + cTypeHint(result));
        valid = false;
    }
    else if (result != types_.error() && result->kind != TypeKind::voidType) {
        noteCType(decl->returnType, result);
    }
    message->externC = true;
    message->cSymbol = symbol;
    message->externImport = decl->body == nullptr;
    message->isInstance = false;
    return valid;
}

namespace {

// A record with bit-fields that C code given a `type` can reach, or null. bob has MSVC's layout for them everywhere,
// which isn't C's on Linux and macOS.
const Type* reachedBitFields(const Type* type, std::set<const RecordInfo*>& seen)
{
    type = canonical(type);
    if (type == nullptr) {
        return nullptr;
    }
    if (type->kind == TypeKind::pointer || type->kind == TypeKind::optional || type->kind == TypeKind::fixedArray) {
        return reachedBitFields(type->inner, seen);
    }
    if (type->kind == TypeKind::payloadEnum) {
        for (const auto& member : type->enumInfo->members) {
            if (const Type* found = reachedBitFields(member.payload, seen)) {
                return found;
            }
        }
        return nullptr;
    }
    if (type->kind != TypeKind::record || !seen.insert(type->record).second) {
        return nullptr;
    }
    for (const FieldInfo& field : type->record->fields) {
        if (field.bitWidth != 0) {
            return type;
        }
        if (const Type* found = reachedBitFields(field.type, seen)) {
            return found;
        }
    }
    return nullptr;
}

}

// Whether a vector of at least `size` bytes is stored somewhere in a `type`.
static bool holdsVector(const Type* type, uint64_t size = 0)
{
    type = canonical(type);
    switch (type->kind) {
    case TypeKind::vector:
        return sizeOf(type) >= size;
    case TypeKind::fixedArray:
        return holdsVector(type->inner, size);
    case TypeKind::record:
        return std::any_of(type->record->fields.begin(), type->record->fields.end(), [size](const FieldInfo& field) { return holdsVector(field.type, size); });
    case TypeKind::payloadEnum:
        return std::any_of(type->enumInfo->members.begin(), type->enumInfo->members.end(),
                           [size](const auto& member) { return member.payload != nullptr && holdsVector(member.payload, size); });
    default:
        return false;
    }
}

// Whether Linux's C compilers disagree about a `type` by value: a union with a vector and an array of over 16 bytes.
// clang (21 and 23) leaves the array out of account and uses an AVX register, where GCC and the ABI use the stack.
static bool isDisputedUnion(const Type* type, uint64_t vectorSize)
{
    type = canonical(type);
    const uint64_t size = sizeOf(type);
    if (size <= 16 || size > vectorSize) {
        return false;
    }
    if (type->kind == TypeKind::fixedArray) {
        return type->count == 1 && isDisputedUnion(type->inner, vectorSize);
    }
    if (type->kind != TypeKind::record) {
        return false;
    }
    bool hasArray = false;
    for (const FieldInfo& field : type->record->fields) {
        const Type* member = canonical(field.type);
        if (isDisputedUnion(member, vectorSize)) {
            return true;
        }
        while (member->kind == TypeKind::fixedArray && member->count == 1) {
            member = canonical(member->inner);
        }
        hasArray = hasArray || (member->kind == TypeKind::fixedArray && sizeOf(member) > 16);
    }
    return type->record->isUnion && hasArray && holdsVector(type);
}

// Whether a part of `type`, `offset` bytes into a record, isn't aligned: as the ABI and clang see it, or as GCC does, which
// looks at the first element of an array and not at the alignment a record was given.
static bool hasUnalignedPart(const Type* type, uint64_t offset, bool asGcc)
{
    type = canonical(type);
    if (!asGcc && offset % alignmentOf(type) != 0) {
        return true;
    }
    if (type->kind == TypeKind::record) {
        for (size_t i = 0; i < type->record->fields.size(); ++i) {
            if (hasUnalignedPart(type->record->fields[i].type, offset + fieldOffset(type->record, i), asGcc)) {
                return true;
            }
        }
        return false;
    }
    if (type->kind == TypeKind::payloadEnum) {
        return std::any_of(type->enumInfo->members.begin(), type->enumInfo->members.end(), [&](const auto& member) {
            return member.payload != nullptr && hasUnalignedPart(member.payload, offset + payloadOffset(type), asGcc);
        });
    }
    if (type->kind == TypeKind::fixedArray) {
        for (uint64_t i = 0; i < (asGcc ? std::min<uint64_t>(type->count, 1) : type->count); ++i) {
            if (hasUnalignedPart(type->inner, offset + i * sizeOf(type->inner), asGcc)) {
                return true;
            }
        }
        return false;
    }
    return offset % alignmentOf(type) != 0;
}

// A signature bob can't pass as C does is an error, not code that passes garbage: a record laid out in another way
// there, one C can't have, or one that C compilers there disagree about.
void Analyzer::checkCTypes()
{
    std::set<std::pair<uint32_t, uint32_t>> reported;   // a type may be read more than once
    for (const CTypeUse& use : cTypeUses_) {
        const Type* passed = canonical(use.type);
        std::set<const RecordInfo*> seen;
        std::string problem;
        if (passed->kind == TypeKind::record && sizeOf(passed) == 0) {
            problem = std::string("', an empty record, can't be in a C function's signature on ") + targetName(*options_.target);
        }
        else if (const Type* flags = reachedBitFields(passed, seen)) {
            problem = std::string("' can't be in a C function's signature on ") + targetName(*options_.target) + ": C can lay out the bit-fields of '" +
                      typeName(flags) + "' in another way there; use an integer and its bits";
        }
        else if (*options_.target == TargetSystem::macos) {
            if (use.place == CPlace::variadic && holdsVector(passed)) {
                // clang (23.1, and Apple's 21) writes these at another place than its va_arg reads.
                problem = "', a record with vectors, can't be a variadic argument on macos: C compilers there don't agree on where it goes; pass a pointer to it";
            }
        }
        else if (isDisputedUnion(passed, static_cast<uint64_t>(options_.processor.vectorSize))) {
            problem = "', a union of a vector and a larger array, can't be in a C function's signature on linux for a processor with AVX: "
                      "C compilers there don't agree on where it goes; pass a pointer to it";
        }
        else if (use.place != CPlace::ordinary && sizeOf(passed) > 16 && sizeOf(passed) <= static_cast<uint64_t>(options_.processor.vectorSize) &&
                 holdsVector(passed, sizeOf(passed))) {
            // GCC (15) puts a named one in an AVX register and clang (21 and 23) on the stack. GCC can't read back a variadic union of them.
            problem = "', a record of one 32-byte vector, can't be an argument of a variadic C function on linux for a processor with AVX: "
                      "C compilers there don't agree on where it goes; pass a pointer to it";
        }
        else if (sizeOf(passed) <= 16 && hasUnalignedPart(passed, 0, false) != hasUnalignedPart(passed, 0, true)) {
            problem = "', a record with unaligned parts in an array or under '@[align:]', can't be in a C function's signature on linux: "
                      "C compilers there don't agree on where it goes; pass a pointer to it";
        }
        if (problem.empty() || !reported.insert({static_cast<uint32_t>(use.range.begin), use.range.copy}).second) {
            continue;
        }
        error(use.range, "sema.unsupported", "'" + typeName(use.type) + problem);
    }
}

// A type in a C signature is checked last: a signature is read before the records in it have their fields.
void Analyzer::noteCType(const Node* node, const Type* type, CPlace place)
{
    if (options_.target.value_or(TargetSystem::windows) == TargetSystem::windows || node == nullptr || type == nullptr) {
        return;
    }
    SourceRange range = node->range;
    if (range.copy == 0 && lookupCopy_ != nullptr) {
        range.copy = lookupCopy_->number;
    }
    cTypeUses_.push_back({range, type, place});
}

bool Analyzer::requireValueType(const Node* node, const Type* type)
{
    if (type->kind == TypeKind::placeholder) {
        unsupported(node, "the type '" + type->name + "'", type->name == "int128" || type->name == "uint128" ? "a later phase" : "phase 9");
        return false;
    }
    if (type->kind == TypeKind::taskGroup) {
        error(node, "sema.notAValue", "a task group exists only as the parameter of 'Tasks run: { [group] … }'; it can't be stored or passed");
        return false;
    }
    if (type->kind == TypeKind::console || type->kind == TypeKind::clock || type->kind == TypeKind::thread || type->kind == TypeKind::cpu ||
        type->kind == TypeKind::target || type->kind == TypeKind::interrupts) {
        error(node, "sema.notAValue", "'" + type->name + "' only takes messages; it has no values to store or pass" +
                                          (type->kind == TypeKind::thread ? "; 'Thread current' answers a 'ThreadId'" : ""));
        return false;
    }
    return true;
}

bool Analyzer::isOwnershipAttribute(const Attribute* attribute)
{
    return (attribute->name == "weak" || attribute->name == "unowned") && attribute->value == nullptr;
}

bool Analyzer::isLockAttribute(const Attribute* attribute)
{
    return attribute->name == "atomic" || attribute->name == "mutex" || attribute->name == "spinLock";
}

// `@[weak]` / `@[unowned]` on a field or variable declaration. A weak reference
// must be optional (it reads as nil once its object is gone); an implicitly
// declared one (`@[weak] me := self;`) is made optional.
Ownership Analyzer::ownershipOf(const Node* declaration, const Type*& type, bool inferred)
{
    Ownership ownership = Ownership::strong;
    const Attribute* found = nullptr;
    for (const Attribute* attribute : declaration->attributes) {
        if (!isOwnershipAttribute(attribute)) {
            continue;
        }
        if (found != nullptr) {
            error(attribute, "sema.invalidOwnership", "a reference is either @[weak] or @[unowned], not both");
            continue;
        }
        found = attribute;
        ownership = attribute->name == "weak" ? Ownership::weak : Ownership::unowned;
    }
    if (found == nullptr || type == types_.error()) {
        return ownership;
    }
    if (refuseHeldBlank(declaration, type, found)) {
        return Ownership::strong;
    }
    const Type* held = canonical(type);
    const bool holdsBlank = isBlank(held) || (isOptional(held) && isBlank(canonical(held->inner)));
    if (!isReference(held) && !holdsBlank) {
        error(found, "sema.invalidOwnership", "only references to objects can be @[" + found->name + "], not a '" + typeName(type) + "'");
        return Ownership::strong;
    }
    if (ownership == Ownership::weak && !isOptional(held)) {
        if (!inferred) {
            error(found, "sema.invalidOwnership",
                  "a weak reference becomes nil when its object is destroyed, so its type must be optional: '" + typeName(type) + "?'");
            return Ownership::strong;
        }
        type = types_.optionalOf(type);
    }
    return ownership;
}

bool Analyzer::rejectBareBlock(const Node* node, const Type* type, const char* where)
{
    if (type->kind == TypeKind::blockToInfer) {
        error(node, "sema.cannotInferBlock",
              std::string("a bare 'block' can't be ") + where + "; write its type, such as 'block { int32 -> bool }'");
        return true;
    }
    return false;
}

OverflowMode Analyzer::overflowFrom(const Node* node, OverflowMode inherited, std::initializer_list<std::string_view> allowed)
{
    OverflowMode mode = inherited;
    for (const Attribute* attribute : node->attributes) {
        if (std::find(allowed.begin(), allowed.end(), attribute->name) == allowed.end()) {
            misplacedAttribute(attribute, "the attribute '@[" + attribute->name + "]' here");
            continue;
        }
        if (attribute->name != "overflow") {
            continue;
        }
        auto value = nodeCast<Identifier>(attribute->value);
        if (value != nullptr && value->name == "trap") {
            mode = OverflowMode::trap;
        }
        else if (value != nullptr && value->name == "wrap") {
            mode = OverflowMode::wrap;
        }
        else if (value != nullptr && value->name == "saturate") {
            mode = OverflowMode::saturate;
        }
        else {
            error(attribute, "sema.invalidAttribute", "'@[overflow: ...]' takes 'trap', 'wrap' or 'saturate'");
        }
    }
    return mode;
}

// ---------------------------------------------------------------------------
// message bodies

// Messages are checked on demand so a caller sees the inferred types of a
// callee's bare `block` parameters; a cycle leaves them to be annotated.
void Analyzer::ensureChecked(MessageInfo* message)
{
    int& state = checkState_[message];
    if (state != 0) {
        return;
    }
    // Nothing to check, and importing makes thousands of them.
    if (message->imported && (message->decl == nullptr || message->decl->body == nullptr)) {
        state = 2;
        return;
    }
    DepthScope depth(*this, message->decl != nullptr ? message->decl->selectorRange : SourceRange{}, 2);
    if (!depth) {
        return;
    }
    state = 1;
    CheckingApart apart(*this);
    unsafeDepth_ = message->decl != nullptr && message->decl->unsafe ? 1 : 0;

    LookupScope scope(*this, message->origin);
    checkMessage(message);
    state = 2;
}

Analyzer::CheckingApart::CheckingApart(Analyzer& analyzer)
    : analyzer_(analyzer), operands_(analyzer.operandChecks_), context_(analyzer.context_), scopes_(std::move(analyzer.scopes_)),
      owners_(std::move(analyzer.scopeOwners_)), overflow_(std::move(analyzer.overflow_)), unsafe_(analyzer.unsafeDepth_)
{
    analyzer.operandChecks_ = nullptr;
    analyzer.scopes_.clear();
    analyzer.scopeOwners_.clear();
    analyzer.overflow_.clear();
    analyzer.unsafeDepth_ = 0;
}

Analyzer::CheckingApart::~CheckingApart()
{
    analyzer_.operandChecks_ = operands_;
    analyzer_.context_ = std::move(context_);
    analyzer_.scopes_ = std::move(scopes_);
    analyzer_.scopeOwners_ = std::move(owners_);
    analyzer_.overflow_ = std::move(overflow_);
    analyzer_.unsafeDepth_ = unsafe_;
}

void Analyzer::checkMessage(MessageInfo* message)
{
    context_ = FunctionContext{message, nullptr, &message->locals, true, 0};
    context_.compileTime = message->compileTimeOnly;
    overflow_ = {message->overflow};
    pushScope();
    if (message->self != nullptr) {
        scopes_.back()["self"] = message->self;
    }
    for (LocalInfo* param : message->params) {
        scopes_.back()[param->name] = param;
    }
    auto body = message->decl != nullptr ? nodeCast<StatementGroup>(message->decl->body) : nullptr;
    if (body != nullptr && !message->imported) {
        collectInheritedContracts(message);
    }
    if (message->decl != nullptr) {
        beginNarrowingMessage(message->decl->body);
    }
    if (body != nullptr) {
        message->errorSection = errorSectionOf(message->decl);
        message->pre = contractSectionOf(message->decl, false);
        message->post = contractSectionOf(message->decl, true);
        bool contracts = false;
        contractsSetting(message->decl, contracts);
        // pre's locals are visible in post, and only there (design §5.6 item 3 decision 5).
        std::unordered_map<std::string, LocalInfo*> preScope;
        if (message->pre != nullptr) {
            size_t first = message->locals.size();
            pushScope();
            checkContractSection(message, message->pre);
            preScope = std::move(scopes_.back());
            popScope();
            layOutContractFrame(message, first);
            context_.narrowed.clear();
        }
        // The body's own variables go when it's left, before the section or post runs.
        keyScope(&body->statements);
        checkStatements(body->statements);
        scopeOwners_.back() = nullptr;
        settleSectionErrors(message);
        resolvePendingDefers(message, false);
        if (message->returnType != types_.voidType() && message->returnType != types_.error() && !message->contractOnly &&
            !alwaysReturns(body->statements)) {
            error(message->decl->selectorRange, "sema.missingReturn",
                  "'" + message->selector + "' doesn't return a value on every path");
        }
        // post runs at every return and the error section after any failure, so neither
        // knows what the body proved.
        context_.narrowed.clear();
        if (message->post != nullptr) {
            auto bodyScope = std::move(scopes_.back());
            scopes_.back().clear();
            if (message->self != nullptr) {
                scopes_.back()["self"] = message->self;
            }
            for (LocalInfo* param : message->params) {
                scopes_.back()[param->name] = param;
            }
            pushScope();
            scopes_.back() = std::move(preScope);
            pushScope();
            checkContractSection(message, message->post);
            popScope();
            popScope();
            scopes_.back() = std::move(bodyScope);
        }
        // Another module's implementations of a protocol and overrides of an open message run its contract too.
        const bool runsElsewhere = message->owner != nullptr && (message->owner->isProtocol || message->contractElsewhere);
        if (runsElsewhere && message->owner->origin.exported && !message->imported) {
            message->exportedPre = message->pre != nullptr;
            message->exportedPost = message->post != nullptr;
        }
        if (message->errorSection != nullptr) {
            // The section sees the parameters, self and fields, not the body's locals.
            auto bodyScope = std::move(scopes_.back());
            scopes_.back().clear();
            if (message->self != nullptr) {
                scopes_.back()["self"] = message->self;
            }
            for (LocalInfo* param : message->params) {
                scopes_.back()[param->name] = param;
            }
            checkErrorSection(message);
            resolvePendingDefers(message, true);
            scopes_.back() = std::move(bodyScope);
        }
    }
    popScope();
    finalizeInferredBlocks(message);
}

void Analyzer::finalizeInferredBlocks(MessageInfo* message)
{
    for (LocalInfo* param : message->params) {
        if (!isBlock(param->type) || !param->type->pending) {
            continue;
        }
        Type* type = const_cast<Type*>(param->type);
        bool complete = type->arityKnown;
        for (const Type* p : type->params) {
            complete = complete && p != nullptr;
        }
        if (!complete) {
            error(static_cast<const MessageParam*>(param->decl)->nameRange, "sema.cannotInferBlock",
                  "the type of block parameter '" + param->name +
                      "' can't be inferred from how it's used; write it as '" + param->name + ": block { T -> R }'");
            param->type = types_.error();
            continue;
        }
        if (type->result == nullptr) {
            type->result = types_.voidType();
        }
        type->pending = false;
        type->name = blockTypeName(type);
    }
}

void Analyzer::checkStatements(const std::vector<Node*>& statements)
{
    const std::vector<Node*>* saved = std::exchange(context_.statements, &statements);
    for (const Node* statement : statements) {
        checkStatement(statement);
        if (context_.message != nullptr && context_.message->threadLocal != nullptr && context_.message->threadLocal->decl == statement) {
            settleThreadLocal(context_.message);
        }
    }
    context_.statements = saved;
}

void Analyzer::checkGroup(const Node* node)
{
    auto group = nodeCast<StatementGroup>(node);
    if (group == nullptr) {
        return;
    }
    overflow_.push_back(overflowFrom(group, overflow(), {"overflow"}));
    unsafeDepth_ += group->unsafe ? 1 : 0;
    pushScope(&group->statements);
    checkStatements(group->statements);
    popScope();
    unsafeDepth_ -= group->unsafe ? 1 : 0;
    overflow_.pop_back();
}

bool Analyzer::requireUnsafe(const Node* site, const std::string& what, const char* why)
{
    if (unsafeDepth_ > 0) {
        return true;
    }
    error(site, "sema.unsafeRequired",
          what + " " + why + ", so it needs an unsafe region: 'unsafe msg', 'unsafe { … }' or 'unsafe ( … )'");
    return false;
}

void Analyzer::checkCondition(const Node* condition, const char* statement)
{
    const Type* type = check(condition, types_.boolType());
    if (type != types_.boolType() && type != types_.error()) {
        error(condition, "sema.conditionNotBool",
              std::string("the condition of '") + statement + "' must be a bool, not '" + typeName(type) + "'");
    }
}

void Analyzer::checkStatement(const Node* statement)
{
    DepthScope depth(*this, statement->range, 2);
    if (!depth) {
        return;
    }
    const bool threadLocal = context_.message != nullptr && context_.message->threadLocal != nullptr && context_.message->threadLocal->decl == statement;
    if (statement->kind != NodeKind::statementGroup && !threadLocal) {   // declareThreadLocal checked its attributes
        for (const Attribute* attribute : statement->attributes) {
            bool placement = (attribute->name == "stack" || attribute->name == "heap") && attribute->value == nullptr;
            bool declaration = statement->kind == NodeKind::variableDecl ||
                               (statement->kind == NodeKind::assignment && nodeCast<Identifier>(static_cast<const Assignment*>(statement)->target) != nullptr);
            if (isOwnershipAttribute(attribute) && declaration) {
                continue;
            }
            if (attribute->name == "align" && statement->kind == NodeKind::variableDecl) {
                continue;
            }
            if (attribute->name == "threadLocal" && declaration) {
                error(attribute, "sema.invalidThreadLocal", "'@[threadLocal]' goes on a declaration at unit level; a local belongs to one call already");
                continue;
            }
            if (isLockAttribute(attribute) && declaration) {
                error(attribute, "sema.invalidAttribute",
                      "a local belongs to one task (a started block gets a copy), so it has nothing to share; make it an @[" + attribute->name +
                          "] field of a class and share the object");
                continue;
            }
            if (!placement) {
                misplacedAttribute(attribute, "the attribute '@[" + attribute->name + "]' on a statement");
            }
        }
    }
    switch (statement->kind) {
    case NodeKind::variableDecl: {
        auto decl = static_cast<const VariableDecl*>(statement);
        if (decl->name == "_") {
            error(decl->nameRange, "sema.invalidDiscard", "'_' isn't a variable, so it has no type; '_ := value;' works the value out and lets it go");
            break;
        }
        const Type* type = resolveType(decl->type);
        requireValueType(decl->type, type);
        if (type->kind == TypeKind::blockToInfer) {
            if (decl->initializer == nullptr) {
                error(decl->type, "sema.cannotInferBlock",
                      "a bare 'block' variable needs an initializer to take its type from, or write its type, such as 'block { T -> R }'");
                type = types_.error();
            }
            else {
                type = check(decl->initializer, nullptr);
                if (!isBlock(type) && type != types_.error()) {
                    error(decl->initializer, "sema.typeMismatch", "'" + decl->name + "' is a block, but this is a '" + typeName(type) + "'");
                    type = types_.error();
                }
            }
        }
        else if (decl->initializer != nullptr) {
            const Type* initType = check(decl->initializer, type);
            requireAssignable(decl->initializer, initType, type, "initialize");
        }
        else if (isBlankClass(type)) {
            error(decl->nameRange, "sema.missingInitializer", "'" + decl->name + "' needs a value: " + blankHasNoDefault(type));
        }
        else if (isClass(type) && !hasAttribute(statement, "unowned")) {
            checkDefaultObject(decl, type);
        }
        else if (isNonNullWord(type)) {
            error(decl->nameRange, "sema.uninitializedReference",
                  "'" + decl->name + "' is a " + nonNullWordName(type) + ", which is never null, so it needs a value; declare it '[" +
                      typeName(type) + "]?' to start it as nil");
        }
        else if (canonical(type)->kind == TypeKind::classObject) {
            error(decl->nameRange, "sema.uninitializedReference",
                  "'" + decl->name + "' is a '" + typeName(type) + "' and has no default; give it one ('" + decl->name + " := " +
                      (isClassValue(type) ? typeName(canonical(type)->inner) : "obj class") + "') or declare it '" +
                      (isClassValue(type) ? "[" + typeName(type) + "]" : typeName(type)) + "?'");
        }
        else if (needsFirstValue(type)) {
            error(decl->nameRange, "sema.missingInitializer", "'" + decl->name + "' needs a value: " + noDefaultReason(type));
        }
        else if (const Type* blank = blankWithoutDefault(type)) {
            error(decl->nameRange, "sema.missingInitializer", "'" + decl->name + "' needs a value: " + blankHasNoDefault(blank));
        }
        Ownership ownership = ownershipOf(statement, type, false);
        if (ownership == Ownership::unowned && decl->initializer == nullptr && isClass(canonical(type))) {
            error(decl->nameRange, "sema.invalidOwnership",
                  "'" + decl->name + "' is @[unowned] and needs a value: a new object would be destroyed at once");
        }
        LocalInfo* local = declareLocal(decl->name, type, decl, decl->nameRange);
        local->ownership = ownership;
        model_.localRefs[decl->id] = local;
        if (decl->initializer != nullptr) {
            noteAssignment(local, model_.typeOf(decl->initializer), decl->initializer);
            noteBlockValue(local, decl->initializer);
        }
        for (const Attribute* attribute : statement->attributes) {
            if (attribute->name == "align" && alignAttribute(attribute, local->align) && !isPointee(type)) {
                error(attribute, "sema.invalidAttribute",
                      "'@[align:]' places plain data (numbers, records, fixed arrays …), not a '" + typeName(type) + "'");
            }
        }
        checkPlacementAttributes(statement);
        break;
    }
    case NodeKind::assignment:
        checkAssignment(static_cast<const Assignment*>(statement));
        checkPlacementAttributes(statement);
        break;
    case NodeKind::destructuring:
        checkDestructuring(static_cast<const Destructuring*>(statement));
        break;
    case NodeKind::expressionStmt: {
        const Node* expression = static_cast<const ExpressionStmt*>(statement)->expression;
        statementExpression_ = expression;
        noteUnused(expression);
        const Type* type = check(expression, nullptr);
        if (inPlainContract() && type == types_.boolType()) {
            error(statement, "sema.bareCondition", "a condition on its own does nothing in a 'pre' or 'post'; write 'check that: …'");
        }
        refuseDropped(expression, type);
        break;
    }
    case NodeKind::contractSection:
        // Checked before (pre) and after (post) the body; one elsewhere is a parse error.
        break;
    case NodeKind::returnStmt:
        checkReturn(static_cast<const ReturnStmt*>(statement));
        break;
    case NodeKind::failStmt:
        checkFail(static_cast<const FailStmt*>(statement));
        break;
    case NodeKind::deferStmt:
        checkDefer(static_cast<const DeferStmt*>(statement));
        break;
    case NodeKind::errorSection:
        // Checked after the body (checkErrorSection); one elsewhere is a parse error.
        break;
    case NodeKind::ifStmt:
        checkIfStatement(static_cast<const IfStmt*>(statement));
        break;
    case NodeKind::whileStmt:
    case NodeKind::forStmt:
    case NodeKind::loopStmt:
        checkLoopStatement(statement);
        break;
    case NodeKind::breakStmt:
    case NodeKind::continueStmt:
        if (context_.loopDepth == 0 && context_.inDefer > 0) {
            error(statement, "sema.deferLeaves", "a 'defer' body runs as its scope ends, so it can't leave with 'break' or 'continue'");
        }
        else if (context_.loopDepth == 0 && context_.returnsFromBlock) {
            reportJumpLeavesBlock(statement);
        }
        else if (context_.loopDepth == 0) {
            error(statement, "sema.jumpOutsideLoop",
                  std::string("'") + (statement->kind == NodeKind::breakStmt ? "break" : "continue") + "' is only valid inside a loop");
        }
        break;
    case NodeKind::caseStmt: {
        killAssignedIn(statement);
        auto entry = context_.narrowed;
        context_.branchStarts.push_back(entry);
        checkCase(static_cast<const CaseStmt*>(statement));
        context_.branchStarts.pop_back();
        context_.narrowed = entry;
        break;
    }
    case NodeKind::statementGroup:
        if (hasAttribute(statement, "compiletime")) {
            checkCompileTimeBlock(static_cast<const StatementGroup*>(statement));
            break;
        }
        checkGroup(statement);
        break;
    case NodeKind::error:
        break;
    default:
        error(statement, "sema.notAStatement", std::string("unexpected ") + nodeKindName(statement->kind) + " in a statement list");
        break;
    }
}

// A task whose failure nobody could handle.
void Analyzer::refuseDropped(const Node* expression, const Type* type)
{
    const Type* task = canonical(type);
    if (auto marked = nodeCast<AttributedExpr>(expression); marked != nullptr && marked->async) {
        expression = marked->expression;
    }
    bool sent = expression->kind == NodeKind::unarySend || expression->kind == NodeKind::keywordSend || expression->kind == NodeKind::binarySend;
    if (sent && isTask(task) && task->key != nullptr) {
        error(expression, "sema.droppedFailure",
              "this starts a '" + typeName(task) + "' and drops it, so its failure could never be handled; keep the task and 'wait' "
              "for it (with 'ifFailed { }' or the 'error' section)");
    }
}

void Analyzer::checkAssignment(const Assignment* assignment)
{
    if (isDiscard(assignment)) {
        for (const Attribute* attribute : assignment->attributes) {
            error(attribute, "sema.invalidDiscard", "'@[" + attribute->name + "]' goes on a variable, and '_' isn't one");
        }
        const Type* type = check(assignment->value, nullptr);
        if (type != types_.error() && !isValueType(type)) {
            error(assignment->value, "sema.cannotInfer", "'_ :=' needs a value to let go of, not '" + typeName(type) + "'");
        }
        refuseDropped(assignment->value, type);
        return;
    }
    if (inPlainContract()) {
        auto identifier = nodeCast<Identifier>(assignment->target);
        const LocalInfo* local = identifier != nullptr ? lookupLocal(identifier->name) : nullptr;
        bool field = assignment->target->kind == NodeKind::selfExpr ||
                     (local != nullptr && local->isLockedValue) ||
                     (identifier != nullptr && local == nullptr &&
                      (selfField(identifier->name) != nullptr || lookupName(identifier->name).threadLocal != nullptr));
        if (field) {
            error(assignment->target, "sema.contractChanges",
                  "a 'pre' or 'post' must not change anything, since plain contracts can be compiled out; assign locals only");
        }
    }
    if (assignment->target->kind == NodeKind::selfExpr) {
        checkSelfAssignment(assignment);
        return;
    }
    if (auto identifier = nodeCast<Identifier>(assignment->target)) {
        if (LocalInfo* local = lookupLocal(identifier->name)) {
            for (const Attribute* attribute : assignment->attributes) {
                if (isOwnershipAttribute(attribute)) {
                    error(attribute, "sema.invalidOwnership",
                          "@[" + attribute->name + "] goes on the declaration of '" + identifier->name + "', not on an assignment");
                }
            }
            model_.localRefs[identifier->id] = local;
            remember(identifier, local->type);
            if (local->readOnly) {
                error(identifier, "sema.assignToReadOnly",
                      "'" + identifier->name + "' is " +
                          (local->isParameter                       ? "a parameter"
                           : nodeCast<BlockParam>(local->decl) != nullptr ? "a block parameter"
                                                                         : "a loop variable") +
                          " and can't be assigned");
            }
            const Type* valueType = check(assignment->value, local->type);
            requireAssignable(assignment->value, valueType, local->type, "assign");
            noteAssignment(local, valueType, assignment->value);
            noteBlockValue(local, assignment->value);
            return;
        }
        if (const FieldInfo* field = selfField(identifier->name)) {
            for (const Attribute* attribute : assignment->attributes) {
                if (isOwnershipAttribute(attribute)) {
                    error(attribute, "sema.invalidOwnership", "@[" + attribute->name + "] goes on the declaration of field '" + field->name + "'");
                }
            }
            lookupLocal("self");
            model_.selfFieldRefs[identifier->id] = field;
            remember(identifier, field->type);
            checkOutsideFieldName(identifier, field);
            refuseWindowsOnly(identifier->range, field);
            if (const LocalInfo* self = valueSelf(identifier); self != nullptr && self->readOnly) {
                error(identifier, "sema.assignToReadOnly",
                      "'" + identifier->name + "' is a field of 'self', which is a copy of the record here; make the message @[mutating] to change "
                      "the receiver, or answer a new value");
            }
            checkMutexUse(identifier, field);
            refuseReadOnlyField(identifier, field, nullptr);
            const Type* valueType = check(assignment->value, field->type);
            requireAssignable(assignment->value, valueType, field->type, "assign");
            checkAtomicUpdate(assignment->value, field);
            return;
        }
        const bool makes = context_.message != nullptr && context_.message->threadLocal != nullptr && context_.message->threadLocal->decl == assignment;
        if (const Declaration declared = lookupName(identifier->name, identifier->range); declared.threadLocal != nullptr && !makes) {
            const Type* type = declarationValue(declared, identifier);
            remember(identifier, type);
            assignThreadLocal(assignment, type);
            return;
        }
        if (lookupName(identifier->name).constant != nullptr) {
            error(identifier, "sema.assignToConstant", "'" + identifier->name + "' is a constant and can't be assigned");
            check(assignment->value, nullptr);
            return;
        }
        if (isTypeName(identifier->name) || (!model_.program.name.empty() && identifier->name == model_.program.name)) {
            error(identifier, "sema.assignToType", "'" + identifier->name + "' is a type and can't be assigned");
            check(assignment->value, nullptr);
            return;
        }
        // Implicit declaration: the value is checked before the name exists, so
        // `count := count + 1` with an unknown `count` is an undeclared-identifier error.
        const Type* valueType = check(assignment->value, nullptr);
        if (valueType != types_.error() && !isValueType(valueType)) {
            error(assignment->value, "sema.cannotInfer",
                  "can't infer the type of '" + identifier->name + "' from a value of type '" + typeName(valueType) + "'");
            valueType = types_.error();
        }
        // `cursor := list` where `list` is narrowed: the new variable takes the declared
        // type, so it can be set to nil (or another object) later, and starts narrowed.
        const Type* narrowedValue = nullptr;
        if (model_.narrowedReads.count(assignment->value->id) != 0 || model_.supportedReads.count(assignment->value->id) != 0) {
            narrowedValue = valueType;
            valueType = model_.localOf(assignment->value)->type;
        }
        Ownership ownership = ownershipOf(assignment, valueType, true);
        LocalInfo* local = declareLocal(identifier->name, valueType, assignment, identifier->range);
        local->ownership = ownership;
        if (narrowedValue != nullptr) {
            noteAssignment(local, narrowedValue, assignment->value);
        }
        if (isOwnQueueTask(assignment->value)) {
            ownQueueTasks_.insert(local);
        }
        model_.implicitDeclarations.insert(assignment->id);
        model_.localRefs[assignment->id] = local;
        model_.localRefs[identifier->id] = local;
        remember(identifier, valueType);
        noteBlockValue(local, assignment->value);
        return;
    }

    const Node* savedWriteTarget = unionWriteTarget_;
    unionWriteTarget_ = assignment->target;
    const Type* targetType = check(assignment->target, nullptr);
    unionWriteTarget_ = savedWriteTarget;
    checkChange(assignment->target, assignment->target, ":=");
    if (namesThreadLocal(assignment->target)) {
        assignThreadLocal(assignment, targetType);
        return;
    }
    auto access = nodeCast<FieldAccess>(assignment->target);
    bool objectField = access != nullptr && isClass(model_.typeOf(access->receiver));
    if (access != nullptr && !objectField && !reachesThroughPointer(assignment->target)) {
        const LocalInfo* root = rootLocal(assignment->target);
        if (root == nullptr && !rootsAtObjectField(assignment->target) && targetType != types_.error()) {
            error(assignment->target, "sema.notAssignable", "only fields of variables can be assigned");
        }
        else if (root != nullptr && root->readOnly) {
            error(assignment->target, "sema.assignToReadOnly", "'" + root->name + "' is read-only, so its fields can't be assigned");
        }
    }
    const Type* valueType = check(assignment->value, targetType);
    requireAssignable(assignment->value, valueType, targetType, "assign");
    if (access != nullptr) {
        checkBitFieldLiteral(assignment->value, model_.fieldOf(access));
    }
    if (objectField) {
        if (const FieldInfo* field = model_.fieldOf(access)) {
            checkAtomicUpdate(assignment->value, field);
        }
    }
}

void Analyzer::checkReturn(const ReturnStmt* statement)
{
    if (context_.inDefer > 0) {
        error(statement, "sema.deferLeaves", "a 'defer' body runs as its scope ends, so it can't 'return'");
        for (const Node* value : statement->values) {
            check(value, nullptr);
        }
        return;
    }
    noteForDoReturn(!statement->values.empty());
    if (const InlinedBlock* block = innermostInlined(); block != nullptr && block->kind == InlinedKind::ifNil && block->statement) {
        reportReturnInNilBlock(statement, *block);
        for (const Node* value : statement->values) {
            check(value, nullptr);
        }
        return;
    }
    if (context_.returnsFromBlock) {
        checkBlockReturn(statement);
        return;
    }
    if (inPlainContract()) {
        error(statement, "sema.returnInContract",
              "a 'pre' or 'post' only checks; to answer a stand-in result when a check is false, return from its 'error { }' block");
        for (const Node* value : statement->values) {
            check(value, nullptr);
        }
        return;
    }
    if (!context_.allowReturn) {
        error(statement, "sema.returnOutsideMessage", "'return' belongs in a message or a block; there's nothing here to return from");
        for (const Node* value : statement->values) {
            check(value, nullptr);
        }
        return;
    }
    const Type* returnType = context_.message->returnType;
    if (statement->values.size() > 1) {
        error(statement, "sema.severalResults", "a message or block answers one value; answer several as a tuple: 'return [a, b];' with '-> tuple [A, B]'");
        return;
    }
    if (statement->values.empty()) {
        if (returnType != types_.voidType() && returnType != types_.error()) {
            error(statement, "sema.missingReturnValue",
                  "'" + context_.message->selector + "' must return a value of type '" + typeName(returnType) + "'");
        }
        return;
    }
    if (returnType == types_.voidType()) {
        error(statement->values[0], "sema.unexpectedReturnValue",
              "'" + context_.message->selector + "' has no return type; add one such as '-> int32' or remove the value");
        noteUnused(statement->values[0]);
        check(statement->values[0], nullptr);
        return;
    }
    const Type* valueType = check(statement->values[0], returnType);
    requireAssignable(statement->values[0], valueType, returnType, "return");
}

// `return` in a block that runs as its own function leaves that block, like a C++ lambda.
void Analyzer::checkBlockReturn(const ReturnStmt* statement)
{
    if (statement->values.size() > 1) {
        error(statement, "sema.severalResults", "a message or block answers one value; answer several as a tuple: 'return [a, b];' with '-> tuple [A, B]'");
        return;
    }
    const Type* result = context_.blockResult;
    if (result == nullptr) {
        const Type* hint = context_.blockHint;
        const Type* type = statement->values.empty() ? types_.voidType() : check(statement->values[0], hint);
        if (type == types_.nilType() && hint != nullptr && canonical(hint)->kind == TypeKind::optional) {
            type = hint;
        }
        context_.blockReturns->push_back({statement, type});
        return;
    }
    if (statement->values.empty()) {
        if (result != types_.voidType() && result != types_.error()) {
            error(statement, "sema.missingReturnValue", "this block must produce a '" + typeName(result) + "'; write 'return value;'");
        }
        return;
    }
    if (result == types_.voidType()) {
        error(statement->values[0], "sema.unexpectedReturnValue",
              "this block has no result, so its 'return' can't carry a value; 'return' in a block leaves the block, not '" +
                  context_.message->selector + "'");
        noteUnused(statement->values[0]);
        check(statement->values[0], nullptr);
        return;
    }
    const Type* valueType = check(statement->values[0], result);
    requireAssignable(statement->values[0], valueType, result, "return");
}

// D4: a block answers only through `return`. `declared` is its result type, or null to infer
// it from the returns; `wantsValue` says the code around uses its value even then.
const Type* Analyzer::finishBlockResult(const BlockLiteral* block, const Type* declared, bool wantsValue,
                                        const std::vector<std::pair<const Node*, const Type*>>& returns, const char* wants)
{
    const std::vector<Node*>& statements = block->statements;
    auto last = statements.empty() ? nullptr : nodeCast<ExpressionStmt>(statements.back());
    const Type* result = declared;
    if (result == nullptr) {
        const Node* bare = nullptr;
        const Node* valued = nullptr;
        for (const auto& [node, type] : returns) {
            if (type == types_.error()) {
                return types_.error();
            }
            (type == types_.voidType() ? bare : valued) = node;
        }
        if (bare != nullptr && valued != nullptr) {
            error(bare, "sema.missingReturnValue", "another 'return' in this block gives a value, so this one must too");
            return types_.error();
        }
        result = types_.voidType();
        const Type* common = nullptr;
        for (const auto& [node, type] : returns) {
            if (type == types_.voidType()) {
                continue;
            }
            const Type* joined = common == nullptr ? decay(type) : commonType(common, decay(type));
            if (joined == nullptr) {
                error(node, "sema.typeMismatch",
                      "this 'return' gives '" + typeName(type) + "' but the block's other results are '" + typeName(common) + "'");
                return types_.error();
            }
            common = joined;
        }
        if (common != nullptr) {
            result = common;
            for (const auto& [node, type] : returns) {
                noteExecutorLoss(node, decay(type), common);
            }
        }
    }
    if (result == types_.error()) {
        return result;
    }
    bool needsValue = result != types_.voidType() || (declared == nullptr && wantsValue);
    if (needsValue && !alwaysReturns(statements)) {
        const Type* lastType = last != nullptr ? model_.typeOf(last->expression) : nullptr;
        std::vector<FixIt> fixes;
        if (lastType != nullptr && lastType != types_.voidType() && lastType != types_.error()) {
            fixes = blockReturnFix(block, last);
        }
        if (!oldValueReported_.insert(block).second) {
            return types_.error();
        }
        std::string wanted = result != types_.voidType() ? "must give a '" + typeName(result) + "'" : wants;
        diagnostics_.error(statements.empty() ? block->range : statements.back()->range, "sema.missingBlockValue",
                           "this block " + wanted + ", and a block answers only through 'return': end it with 'return value;'", fixes);
        return types_.error();
    }
    if (last != nullptr && statements.size() == 1 && hasNoEffect(last->expression) && oldValueReported_.insert(last).second) {
        std::vector<FixIt> fixes;
        if (declared == nullptr) {
            fixes = blockReturnFix(block, last);
        }
        diagnostics_.error(last->range, "sema.blockWithoutEffect",
                           "this block works out a value and drops it; a block answers only through 'return': '{ return …; }'", fixes);
        // With the fix-it, the value is the block's result: going on from that avoids follow-on errors.
        const Type* lastType = model_.typeOf(last->expression);
        if (declared == nullptr && lastType != nullptr && lastType != types_.error() && isValueType(lastType)) {
            return decay(lastType);
        }
    }
    return result;
}

// An expression that only works out a value (design §3.5a E2).
bool Analyzer::hasNoEffect(const Node* expression) const
{
    switch (expression->kind) {
    case NodeKind::integerLiteral:
    case NodeKind::realLiteral:
    case NodeKind::stringLiteral:
    case NodeKind::charLiteral:
    case NodeKind::boolLiteral:
    case NodeKind::nilLiteral:
    case NodeKind::identifier:
    case NodeKind::selfExpr:
        return true;
    case NodeKind::fieldAccess:
        return hasNoEffect(static_cast<const FieldAccess*>(expression)->receiver);
    case NodeKind::unarySend:
    case NodeKind::binarySend: {
        const SendInfo* info = model_.sendOf(expression);
        if (info == nullptr) {
            return false;
        }
        switch (info->kind) {
        case SendKind::arithmetic:
        case SendKind::bitwise:
        case SendKind::shift:
        case SendKind::comparison:
        case SendKind::logicalAnd:
        case SendKind::logicalOr:
        case SendKind::negate:
        case SendKind::boolNot:
        case SendKind::coreCall:
        case SendKind::referenceCompare:
        case SendKind::constant:
        case SendKind::fieldGet:
            break;
        default:
            return false;
        }
        if (auto unary = nodeCast<UnarySend>(expression)) {
            return hasNoEffect(unary->receiver);
        }
        auto binary = static_cast<const BinarySend*>(expression);
        return hasNoEffect(binary->receiver) && hasNoEffect(binary->argument);
    }
    default:
        return false;
    }
}

// The innermost inlined block around the statement being checked (a for-do body doesn't count).
const InlinedBlock* Analyzer::innermostInlined() const
{
    for (auto it = context_.inlinedBlocks.rbegin(); it != context_.inlinedBlocks.rend(); ++it) {
        if (it->kind != InlinedKind::forBody) {
            return &*it;
        }
    }
    return nullptr;
}

const Type* Analyzer::checkInlinedBlock(const BlockLiteral* literal, const Type* result, bool wantsValue, const Type* hint,
                                        const InlinedBlock& marker)
{
    bool savedReturns = context_.returnsFromBlock;
    const Type* savedResult = context_.blockResult;
    auto savedReturnList = context_.blockReturns;
    const Type* savedHint = context_.blockHint;
    auto savedForDo = context_.forDoResults;
    int savedLoopDepth = context_.loopDepth;
    int savedDefer = context_.inDefer;
    std::vector<std::pair<const Node*, const Type*>> returns;
    std::vector<LocalInfo*> forDoResults;
    context_.returnsFromBlock = true;
    context_.blockResult = result;
    context_.blockReturns = &returns;
    context_.blockHint = hint != nullptr && hint != types_.voidType() && isValueType(hint) ? hint : nullptr;
    context_.forDoResults = &forDoResults;
    context_.loopDepth = 0;
    context_.inDefer = 0;
    context_.inlinedBlocks.push_back(marker);
    checkStatements(literal->statements);
    context_.inlinedBlocks.pop_back();
    context_.returnsFromBlock = savedReturns;
    context_.blockResult = savedResult;
    context_.blockReturns = savedReturnList;
    context_.blockHint = savedHint;
    context_.forDoResults = savedForDo;
    context_.loopDepth = savedLoopDepth;
    context_.inDefer = savedDefer;
    const Type* type = finishBlockResult(literal, result, wantsValue, returns);
    for (LocalInfo* local : forDoResults) {
        local->type = type == types_.error() ? types_.voidType() : type;
    }
    return type;
}

void Analyzer::checkFor(const ForStmt* statement)
{
    pushScope(statement);
    const Type* declared = statement->variableType != nullptr ? resolveType(statement->variableType) : nullptr;
    const Type* elementType = types_.error();
    auto interval = nodeCast<KeywordSend>(statement->iterable);
    if (const Type* ordinal = checkOrdinalIterable(statement->iterable)) {
        elementType = ordinal;
        if (declared != nullptr && ordinal != types_.error() && requireAssignable(statement->iterable, ordinal, declared, "iterate")) {
            elementType = declared;
        }
    }
    else if (interval == nullptr || interval->selector != "to:") {
        elementType = checkCollectionIterable(statement);
        if (elementType == nullptr) {
            checkForDo(statement, forDoSubject_, declared);
            popScope();
            return;
        }
        if (declared != nullptr && elementType != types_.error() && requireAssignable(statement->iterable, elementType, declared, "iterate")) {
            elementType = declared;
        }
    }
    else {
        const Type* common = nullptr;
        if (!isUntypedLiteral(interval->receiver)) {
            const Type* left = check(interval->receiver, nullptr);
            const Type* hint = isInteger(decay(left)) ? decay(left) : isOrdinal(left) ? decay(left) : declared;
            const Type* right = check(interval->arguments[0], hint);
            common = left == types_.error() || right == types_.error() ? types_.error() : commonType(decay(left), decay(right));
            if (common == nullptr) {
                error(interval, "sema.typeMismatch",
                      "mismatched types in the bounds of the interval: '" + typeName(left) + "' and '" + typeName(right) + "'");
                common = types_.error();
            }
            if (isEnum(common)) {
                addSend(interval, SendKind::enumRange, "to:", common, common);
                remember(interval, common);
                elementType = common;
                common = nullptr;
            }
        }
        else {
            common = checkOperandPair(interval->receiver, interval->arguments[0], declared, "the bounds of the interval", interval);
        }
        if (common != nullptr && common != types_.error() && !isInteger(common)) {
            error(interval, "sema.invalidInterval", "the bounds of an interval must be integers or enum members, not '" + typeName(common) + "'");
            common = types_.error();
        }
        // `common` is null for an enum interval, which is already recorded.
        if (common != nullptr) {
            elementType = common;
        }
        if (declared != nullptr && elementType != types_.error() && requireAssignable(interval, elementType, declared, "iterate")) {
            elementType = declared;
        }
        if (common != nullptr) {
            addSend(interval, SendKind::interval, "to:", elementType, elementType);
            remember(interval, elementType);
        }
    }
    // A pattern's tuple lives in a hidden loop variable that its names are read from.
    LocalInfo* local = declareLocal(statement->pattern.empty() ? statement->variable : " for.pattern", elementType, statement,
                                    statement->variableRange);
    local->readOnly = true;
    model_.localRefs[statement->id] = local;
    if (!statement->pattern.empty()) {
        bindLoopPattern(statement, elementType);
    }
    ++context_.loopDepth;
    checkGroup(statement->body);
    --context_.loopDepth;
    popScope();
}

// `for x in obj` where obj's class has a `do:` (design §5.5, D19): checked as the send
// `subject do: { [x] body }`, whose block answers true to carry on. The body keeps the
// meaning of a loop body (`return` leaves the enclosing function, `break`, `continue`);
// codegen routes those through the hidden state and result variables.
void Analyzer::checkForDo(const ForStmt* statement, const Type* subjectType, const Type* declared)
{
    if (!statement->pattern.empty()) {
        error(statement->pattern.front(), "sema.notIterable", "a 'for' over a 'do:' binds one name; destructure the element inside the body");
        return;
    }
    ast::AstArena& arena = model_.syntheticNodes;
    SourceRange at = statement->iterable->range;
    auto info = std::make_unique<ForDoInfo>();
    ForDoInfo* forDo = info.get();
    model_.forDoInfos.push_back(std::move(info));
    forDo->loop = statement;
    forDo->declared = declared;

    auto send = arena.make<KeywordSend>(at);
    std::string suffix = std::to_string(statement->id);
    forDo->subject = declareLocal(" for.subject" + suffix, subjectType, send, at);
    forDo->state = declareLocal(" for.state" + suffix, types_.integer(32, true), send, at);
    // What a `return` in the body gives: the enclosing function's result, which an
    // inferred block only knows once it's checked.
    const Type* result = types_.voidType();
    bool pendingResult = context_.returnsFromBlock && context_.blockResult == nullptr && context_.forDoResults != nullptr;
    if (context_.returnsFromBlock && context_.blockResult != nullptr) {
        result = context_.blockResult;
    }
    else if (!context_.returnsFromBlock && context_.message != nullptr && context_.message->returnType != nullptr) {
        result = context_.message->returnType;
    }
    forDo->result = declareLocal(" for.result" + suffix, result, send, at);
    if (pendingResult) {
        context_.forDoResults->push_back(forDo->result);
    }

    auto receiver = arena.make<Identifier>(at);
    receiver->name = forDo->subject->name;
    receiver->parent = send;
    auto param = arena.make<BlockParam>(statement->variableRange);
    param->name = statement->variable;
    auto literal = arena.make<BlockLiteral>(statement->body->range);
    literal->params.push_back(param);
    literal->statements = static_cast<const StatementGroup*>(statement->body)->statements;
    param->parent = literal;
    literal->parent = send;
    send->receiver = receiver;
    send->selector = "do:";
    send->partRanges.push_back(at);
    send->arguments.push_back(literal);
    send->parent = const_cast<ForStmt*>(statement);
    forDo->send = send;
    forDo->body = literal;
    const_cast<ForStmt*>(statement)->lowered = send;
    model_.forDoLoops[statement->id] = forDo;

    forDoLiterals_[literal] = forDo;
    ++context_.loopDepth;
    noteUnused(send);
    check(send, nullptr);
    --context_.loopDepth;
    forDoLiterals_.erase(literal);
    if (forDo->block == nullptr) {
        // The send didn't reach the block (an error was reported); keep codegen away from it.
        model_.forDoLoops.erase(statement->id);
        const_cast<ForStmt*>(statement)->lowered = nullptr;
    }
}

// The block of a for-do loop: one parameter, the loop variable, and the body as statements.
// It answers bool; the enclosing function's `return` context stays in force.
const Type* Analyzer::checkForDoBody(const BlockLiteral* block, BlockInfo* info, const Type* expected, ForDoInfo* forDo)
{
    const Type* subject = forDo->subject->type;
    if (expected != nullptr && (expected->params.size() != 1 || expected->result == nullptr ||
                                canonical(expected->result)->kind != TypeKind::boolType)) {
        error(forDo->loop->iterable, "sema.notIterable",
              "'for' runs through the 'do:' of '" + typeName(subject) + "', so that 'do:' must take a block with one parameter that answers "
                                                                      "'bool' (true carries on, false stops), not '" +
                  typeName(expected) + "'");
        info->type = types_.error();
        return types_.error();
    }
    const Type* element = expected != nullptr ? expected->params[0] : nullptr;
    const Type* declared = forDo->declared;
    if (declared != nullptr && element != nullptr && declared != element && declared != types_.error()) {
        error(forDo->loop->variableRange, "sema.typeMismatch",
              "'" + forDo->loop->variable + "' is declared '" + typeName(declared) + "' but this 'do:' gives '" + typeName(element) + "'");
    }
    const Type* type = element != nullptr ? element : declared;
    if (type == nullptr) {
        error(forDo->loop->variableRange, "sema.cannotInferBlock",
              "the type of '" + forDo->loop->variable + "' can't be inferred from this 'do:'; write it: 'for " + forDo->loop->variable + ": T in …'");
        type = types_.error();
    }
    forDo->block = info;
    model_.forDoBlocks[info] = forDo;

    FunctionContext savedContext = context_;
    auto savedScopes = scopes_.size();
    context_.block = info;
    context_.locals = &info->locals;
    context_.inDefer = 0;
    context_.branchStarts.clear();
    for (auto it = context_.narrowed.begin(); it != context_.narrowed.end();) {
        it = it->first->readOnly ? std::next(it) : context_.narrowed.erase(it);
    }
    pushScope(&block->statements);
    auto param = static_cast<const BlockParam*>(block->params[0]);
    LocalInfo* local = declareLocal(param->name, type, param, param->range);
    local->isParameter = true;
    local->readOnly = true;
    info->params.push_back(local);
    model_.localRefs[param->id] = local;
    lookupLocal(forDo->state->name);
    {
        InlinedGuard body(*this, {block, nullptr, InlinedKind::forBody, false, false, forDo});
        checkStatements(block->statements);
    }
    popScope();
    scopes_.resize(savedScopes);
    scopeOwners_.resize(savedScopes);
    context_ = savedContext;
    closeClosure(block);

    info->type = type == types_.error() ? types_.error() : types_.block({type}, types_.boolType());
    return info->type;
}

// A `return` inside for-do loop bodies leaves through each of them in turn; with a value,
// each one hands it on through its result variable.
void Analyzer::noteForDoReturn(bool hasValue)
{
    for (auto it = context_.inlinedBlocks.rbegin(); it != context_.inlinedBlocks.rend() && it->kind == InlinedKind::forBody; ++it) {
        it->forDo->returns = true;
        if (hasValue) {
            lookupLocal(it->forDo->result->name);
        }
    }
}

void Analyzer::checkCase(const CaseStmt* statement)
{
    if (const LocalInfo* caught = caughtErrorCase(statement)) {
        checkErrorTypeCase(statement, caught);
        return;
    }
    const Type* subject = check(statement->subject, nullptr);
    if (isPayloadEnum(canonical(subject))) {
        checkPayloadEnumCase(statement, canonical(subject));
        return;
    }
    if (isClass(subject)) {
        checkClassCase(statement, subject, nullptr);
        return;
    }
    if (isOptional(subject) && isClass(canonical(subject)->inner)) {
        error(statement->subject, "sema.invalidCaseSubject",
              "a '" + typeName(subject) + "' may be nil; check that first, so this 'case' is only about the object's class");
        checkClassCase(statement, canonical(subject)->inner, nullptr);
        return;
    }
    if (isOrdinal(subject) || isSubrange(subject)) {
        checkEnumCase(statement, subject);
        return;
    }
    if (subject->kind == TypeKind::character) {
        subject = types_.integer(32, false);
    }
    bool usable = isInteger(subject);
    if (!usable && subject != types_.error()) {
        error(statement->subject, "sema.invalidCaseSubject",
              "'case' works on integers, characters, enums, subranges and objects, not on '" + typeName(subject) + "'");
    }

    std::vector<CaseRange> seen;
    auto overlaps = [&](const CaseRange& a, const CaseRange& b) {
        if (subject->isSigned) {
            return static_cast<int64_t>(a.low) <= static_cast<int64_t>(b.high) && static_cast<int64_t>(b.low) <= static_cast<int64_t>(a.high);
        }
        return a.low <= b.high && b.low <= a.high;
    };
    auto constantOf = [&](const Node* node, uint64_t& bits) {
        auto literal = nodeCast<IntegerLiteral>(node);
        if (literal == nullptr) {
            error(node, "sema.caseLabelNotConstant", "case labels must be integer literals or ranges such as '(1 to: 9)'");
            return false;
        }
        remember(literal, subject);
        if (!integerFits(literal->value, literal->negative, subject)) {
            error(literal, "sema.literalOutOfRange", "case label " + literal->text + " doesn't fit in '" + typeName(subject) + "'");
            return false;
        }
        bits = literal->negative ? (~literal->value + 1) : literal->value;
        return true;
    };
    const std::optional<Decided> decided = usable ? decidedValue(statement->subject) : std::nullopt;
    const auto takes = [&](const CaseRange& range) {
        if (subject->isSigned) {
            return static_cast<int64_t>(range.low) <= decided->value && decided->value <= static_cast<int64_t>(range.high);
        }
        return range.low <= static_cast<uint64_t>(decided->value) && static_cast<uint64_t>(decided->value) <= range.high;
    };
    const CaseEntry* taken = nullptr;

    for (const Node* node : statement->entries) {
        auto entry = nodeCast<CaseEntry>(node);
        if (entry == nullptr) {
            continue;
        }
        std::vector<CaseRange> ranges;
        for (const Node* label : entry->labels) {
            if (!usable) {
                break;
            }
            CaseRange range;
            auto interval = nodeCast<KeywordSend>(label);
            if (interval != nullptr && interval->selector == "to:") {
                if (!constantOf(interval->receiver, range.low) || !constantOf(interval->arguments[0], range.high)) {
                    continue;
                }
                bool reversed = subject->isSigned ? static_cast<int64_t>(range.low) > static_cast<int64_t>(range.high) : range.low > range.high;
                if (reversed) {
                    error(label, "sema.emptyCaseRange", "the case range is empty: its first value is greater than its last");
                    continue;
                }
                remember(interval, subject);
            }
            else {
                if (!constantOf(label, range.low)) {
                    continue;
                }
                range.high = range.low;
            }
            bool clash = false;
            for (const CaseRange& other : seen) {
                clash = clash || overlaps(range, other);
            }
            if (clash) {
                error(label, "sema.overlappingCaseLabels", "this case label overlaps an earlier one");
                continue;
            }
            seen.push_back(range);
            ranges.push_back(range);
        }
        model_.caseRanges[entry->id] = ranges;
        if (decided && std::any_of(ranges.begin(), ranges.end(), takes)) {
            taken = entry;
        }

        auto body = nodeCast<BlockLiteral>(entry->body);
        if (body != nullptr) {
            if (!body->params.empty()) {
                error(body->params.front(), "sema.invalidCaseBinding", "a case entry doesn't bind a value; use the subject itself");
            }
            UnusedSide side(*this, body, decided && taken != entry, statement->subject);
            beginBranch();
            pushScope(&body->statements);
            checkCaseBody(statement, body->statements);
            popScope();
        }
    }
    if (decided) {
        model_.decidedCases[statement->id] = taken;
    }
    if (statement->elseBody == nullptr) {
        if (usable) {
            error(statement, "sema.caseNotExhaustive", "a 'case' over an integer needs an 'else' (only enums can be covered completely)");
        }
    }
    else {
        UnusedSide side(*this, statement->elseBody, taken != nullptr, statement->subject);
        beginBranch();
        checkCaseElse(statement);
    }
}

// ---------------------------------------------------------------------------
// expressions

const Type* Analyzer::remember(const Node* node, const Type* type)
{
    type = limitTypeName(node, type);
    model_.expressionTypes[node->id] = type;
    return type;
}

// Declarations and inference can both double a type's name at each step.
const Type* Analyzer::limitTypeName(const Node* node, const Type* type)
{
    if (type == nullptr || type->name.size() <= kMaxTypeName) {
        return type;
    }
    error(node, "sema.typeTooLarge", "this type takes more than " + std::to_string(kMaxTypeName) + " characters to write out; make part of it a record or a class");
    return types_.error();
}

void Analyzer::addSend(const Node* node, SendKind kind, std::string op, const Type* operandType, const Type* resultType)
{
    SendInfo info;
    info.kind = kind;
    info.op = std::move(op);
    info.operandType = operandType;
    info.resultType = resultType;
    info.overflow = overflow();
    model_.sends[node->id] = info;
}

void Analyzer::noteUnused(const Node* expression)
{
    while (expression != nullptr) {
        unusedValues_.insert(expression);
        auto keyword = nodeCast<KeywordSend>(expression);
        if (auto attributed = nodeCast<AttributedExpr>(expression)) {
            expression = attributed->expression;
        }
        else if (keyword != nullptr && keyword->failureHandler) {
            expression = keyword->receiver;
        }
        else {
            return;
        }
    }
}

// D16: a message that gives no result answers the instance it operates on: the receiver,
// or the class for a class-side message. `type` is what the send's own check found.
const Type* Analyzer::answerInstance(const Node* node, const Type* type)
{
    if (type != types_.voidType() || unusedValues_.count(node) != 0) {
        return type;
    }
    auto found = model_.sends.find(node->id);
    const Node* receiver = sendReceiver(node);
    if (found == model_.sends.end() || receiver == nullptr) {
        return type;
    }
    SendInfo& send = found->second;
    switch (send.kind) {
    case SendKind::inlineIf:
    case SendKind::inlineIfNil:
    case SendKind::contractCheck:
    case SendKind::compilerDiagnostic:
    case SendKind::failureHandler:
    case SendKind::classPerform:
        return type;
    default:
        break;
    }
    const std::string selector = send.target != nullptr ? send.target->selector : send.op;
    if (send.kind == SendKind::deferredSend) {
        error(node, "sema.noInstance", "'" + selector + "' is @[deferred]: it runs later, so this send has no value to use");
        return types_.error();
    }
    if (send.target != nullptr && send.target->externC) {
        error(node, "sema.noInstance", "'" + selector + "' is a C function with no result, so there's no value to use");
        return types_.error();
    }
    const bool isObjectSuper = receiver->kind == NodeKind::superExpr && context_.message->isInstance;
    const Type* instance = isObjectSuper ? context_.message->owner->type : model_.typeOf(receiver);
    if (isValueType(instance)) {
        send.answers = instance;
        return instance;
    }
    if (instance != nullptr && instance->kind == TypeKind::meta && isClass(instance->instance) && !instance->instance->classInfo->isProtocol) {
        send.answers = classValueOf(instance->instance);
        return send.answers;
    }
    if (blockValueExpression_ == node) {
        return type;
    }
    error(node, "sema.noInstance",
          "'" + selector + "' has no result, and it isn't sent to an object or a class, so there's no instance to answer; use it as a statement");
    return types_.error();
}

// `@[constant] WM_PAINT := 15;`: a constant with no written type whose value is a bare
// literal (or a negated one) stands for that literal wherever it's used.
const Node* literalConstantValue(const ConstantInfo* constant)
{
    if (constant == nullptr || constant->typeNode != nullptr) {
        return nullptr;
    }
    const Node* value = constant->value;
    if (auto unary = nodeCast<UnarySend>(value); unary != nullptr && unary->selector == "negated") {
        value = unary->receiver;
    }
    if (auto integer = nodeCast<IntegerLiteral>(value); integer != nullptr && integer->suffix.empty()) {
        return constant->value;
    }
    if (auto real = nodeCast<RealLiteral>(value); real != nullptr && real->suffix.empty()) {
        return constant->value;
    }
    return nullptr;
}

const Type* Analyzer::literalConstantType(const Node* value)
{
    bool negated = false;
    if (auto unary = nodeCast<UnarySend>(value)) {
        negated = true;
        value = unary->receiver;
    }
    auto literal = nodeCast<IntegerLiteral>(value);
    if (literal == nullptr) {
        return types_.real64();
    }
    bool negative = literal->negative != negated;
    for (const Type* type : {types_.int32(), types_.int64(), types_.integer(64, false)}) {
        if (integerFits(literal->value, negative, type)) {
            return type;
        }
    }
    return types_.int64();
}

// The bare-literal constant an identifier names, if a local or field doesn't shadow it.
const ConstantInfo* Analyzer::literalConstantRef(const Node* node) const
{
    std::string name = dottedName(node);
    if (name.empty()) {
        return nullptr;
    }
    std::string root = name.substr(0, name.find('.'));
    for (const auto& scope : scopes_) {
        if (scope.count(root) != 0) {
            return nullptr;
        }
    }
    // Looking a name up only reports when given a range, so this changes nothing.
    const ConstantInfo* constant = const_cast<Analyzer*>(this)->lookupName(name).constant;
    return literalConstantValue(constant) != nullptr ? constant : nullptr;
}

bool Analyzer::isUntypedLiteral(const Node* node) const
{
    if (literalConstantRef(node) != nullptr) {
        return true;
    }
    if (auto integer = nodeCast<IntegerLiteral>(node)) {
        return integer->suffix.empty();
    }
    if (auto real = nodeCast<RealLiteral>(node)) {
        return real->suffix.empty();
    }
    if (auto binary = nodeCast<BinarySend>(node)) {
        return isArithmeticOperator(binary->selector) && isUntypedLiteral(binary->receiver) && isUntypedLiteral(binary->argument);
    }
    if (auto unary = nodeCast<UnarySend>(node)) {
        return (unary->selector == "negated" || unary->selector == "abs") && isUntypedLiteral(unary->receiver);
    }
    return false;
}

bool Analyzer::requireAssignable(const Node* node, const Type* from, const Type* to, const char* verb)
{
    if (from == types_.error() || to == types_.error() || to == nullptr) {
        return true;
    }
    if (isBlock(from) && from->pending && isBlock(to)) {
        return unify(from, to, node);
    }
    if (isSelfType(to) && !isSelfType(from) && from->kind != TypeKind::nilType) {
        error(node, "sema.typeMismatch",
              "can't " + std::string(verb) + " a value of type '" + typeName(from) + "' as '" + typeName(to) +
                  "': 'Self' is the class the message was sent to, which may be a subclass, so its objects come from 'self', as in 'self field: value'");
        return false;
    }
    const Type* source = canonical(from);
    const Type* target = canonical(to);
    if (source->kind == target->kind && (source->pending || target->pending) && source->kind != TypeKind::block) {
        return source->pending ? unifyContainer(source, target, node) : unifyContainer(target, source, node);
    }
    if (canWiden(from, to) && (isValueType(from) || from->kind == TypeKind::nilType)) {
        noteExecutorLoss(node, from, to);
        return true;
    }
    if (isCheckedConversion(from, to)) {
        subrangeConversions_[node] = to;
        return true;
    }
    std::string message = std::string("can't ") + verb + " a value of type '" + typeName(from) + "' as '" + typeName(to) + "'";
    if (from->kind == TypeKind::nilType && isClass(to)) {
        message += "; a '" + to->name + "' is never nil, use '" + to->name + "?' to allow it";
    }
    auto name = model_.classValues.find(node->id);
    const ClassInfo* named = name != model_.classValues.end() ? name->second : staticClassOf(node);
    if (named != nullptr && from == types_.classObject() && isClassValue(to) && named->isAbstract()) {
        message += "; " + abstractText(named) + ", and a '" + typeName(to) + "' only holds classes that can be constructed";
    }
    if (isNumeric(from) && isNumeric(to)) {
        message += "; convert it explicitly with " + conversionHint(from, to);
    }
    error(node, "sema.typeMismatch", message);
    return false;
}

const Type* Analyzer::check(const Node* node, const Type* expected)
{
    const Type* type = types_.error();
    DepthScope depth(*this, node->range);
    if (!depth) {
        return remember(node, type);
    }
    if (changedValues_.count(node->id) != 0) {
        return model_.typeOf(node);
    }
    switch (node->kind) {
    case NodeKind::integerLiteral:
        type = checkIntegerLiteral(static_cast<const IntegerLiteral*>(node), expected);
        break;
    case NodeKind::realLiteral:
        type = checkRealLiteral(static_cast<const RealLiteral*>(node), expected);
        break;
    case NodeKind::boolLiteral:
        type = types_.boolType();
        break;
    case NodeKind::nilLiteral:
        type = types_.nilType();
        break;
    case NodeKind::stringLiteral:
        type = types_.string();
        break;
    case NodeKind::interpolatedString:
        type = checkInterpolatedString(static_cast<const InterpolatedString*>(node));
        break;
    case NodeKind::charLiteral:
        type = types_.character();
        break;
    case NodeKind::identifier:
        if (const ConstantInfo* constant = literalConstantRef(node); constant != nullptr && selfField(static_cast<const Identifier*>(node)->name) == nullptr) {
            type = checkLiteralConstant(static_cast<const Identifier*>(node), const_cast<ConstantInfo*>(constant), expected);
        }
        else {
            type = checkIdentifier(static_cast<const Identifier*>(node), expected);
        }
        break;
    case NodeKind::selfExpr: {
        MessageInfo* message = context_.message;
        if (message != nullptr && message->extension != nullptr && message->isInstance) {
            LocalInfo* self = lookupLocal("self");
            model_.localRefs[node->id] = self;
            type = readLocal(node, self, expected);
        }
        else if (message != nullptr && message->extension != nullptr) {
            type = types_.metaOf(message->extension->type);
        }
        else if (message == nullptr || message->owner == nullptr) {
            type = model_.program.type;
        }
        else if (message->isInstance) {
            LocalInfo* self = lookupLocal("self");
            model_.localRefs[node->id] = self;
            type = readLocal(node, self, expected);
        }
        else if (message == message->owner->initializer) {
            error(node, "sema.invalidSelf", "field initializers run before the object exists; they can't use 'self'");
        }
        else {
            type = types_.metaOf(message->owner->type);
            // Below it there may be others it was sent to, so the hidden argument says which.
            if (message->self != nullptr && message->owner->hasSubclasses()) {
                model_.localRefs[node->id] = lookupLocal("self");
            }
        }
        break;
    }
    case NodeKind::superExpr:
        error(node, "sema.invalidSuper", "'super' can only be the receiver of a message");
        break;
    case NodeKind::fieldAccess:
        type = checkFieldAccess(static_cast<const FieldAccess*>(node));
        break;
    case NodeKind::unarySend:
        receivers_.insert(static_cast<const UnarySend*>(node)->receiver);
        type = checkUnary(static_cast<const UnarySend*>(node), expected);
        break;
    case NodeKind::binarySend:
        receivers_.insert(static_cast<const BinarySend*>(node)->receiver);
        type = checkBinary(static_cast<const BinarySend*>(node), expected);
        break;
    case NodeKind::keywordSend:
        if (isTypeMessage(node)) {
            type = checkTypeMessage(static_cast<const KeywordSend*>(node));
            break;
        }
        if (isBareGenericSend(static_cast<const KeywordSend*>(node))) {
            type = check(static_cast<const KeywordSend*>(node)->receiver, nullptr);   // which reports it
            break;
        }
        receivers_.insert(static_cast<const KeywordSend*>(node)->receiver);
        type = checkKeyword(static_cast<const KeywordSend*>(node), expected);
        break;
    case NodeKind::arrayLiteral:
        type = checkArrayLiteral(static_cast<const ArrayLiteral*>(node), expected);
        break;
    case NodeKind::ifExpr:
        type = checkIfExpression(static_cast<const IfExpr*>(node), expected);
        break;
    case NodeKind::caseExpr:
        type = checkCaseExpression(static_cast<const CaseExpr*>(node), expected);
        break;
    case NodeKind::tupleLiteral: {
        auto literal = static_cast<const TupleLiteral*>(node);
        type = checkTupleLiteral(literal, literal->elements, &literal->labels, expected);
        break;
    }
    case NodeKind::blockLiteral:
    {
        const Type* target = expected != nullptr ? canonical(expected) : nullptr;
        if (target != nullptr && isOptional(target) && isCFunction(target->inner)) {
            target = canonical(target->inner);
        }
        if (isCFunction(target)) {
            type = checkCFunctionLiteral(static_cast<const BlockLiteral*>(node), target);
            break;
        }
        type = checkBlockLiteral(static_cast<const BlockLiteral*>(node), isBlock(expected) && (!expected->pending || expected == blockShape_) ? expected : nullptr);
        break;
    }
    case NodeKind::attributedExpr: {
        auto attributed = static_cast<const AttributedExpr*>(node);
        if (attributed->async) {
            type = checkAsyncMark(attributed, expected);
            break;
        }
        if (hasAttribute(attributed, "compiletime")) {
            type = checkCompileTimeExpression(attributed, expected);
            break;
        }
        overflow_.push_back(overflowFrom(attributed, overflow(), {"overflow"}));
        unsafeDepth_ += attributed->unsafe ? 1 : 0;
        type = check(attributed->expression, expected);
        unsafeDepth_ -= attributed->unsafe ? 1 : 0;
        overflow_.pop_back();
        break;
    }
    case NodeKind::error:
        break;
    default:
        error(node, "sema.notAnExpression", std::string("expected an expression, found ") + nodeKindName(node->kind));
        break;
    }
    return remember(node, answerInstance(node, classNameValue(node, type)));
}

// `Counter` anywhere but as the receiver of a message is the class itself, a `Class of: Counter`.
const Type* Analyzer::classNameValue(const Node* node, const Type* type)
{
    const bool isName = node->kind == NodeKind::identifier || node->kind == NodeKind::fieldAccess || node->kind == NodeKind::selfExpr || isTypeMessage(node);
    if (!isName || type->kind != TypeKind::meta || !isClass(type->instance) || typeNames_.count(node) != 0) {
        return type;
    }
    const Node* parent = node->parent;
    if (parent != nullptr && (parent->kind == NodeKind::unarySend || parent->kind == NodeKind::keywordSend) && sendReceiver(parent) == node) {
        return type;
    }
    const Type* value = namedClassValue(node, type->instance);
    if (!isClassValue(value) && !canonical(type->instance)->classInfo->isAbstract()) {
        return type;
    }
    model_.classValues[node->id] = canonical(type->instance)->classInfo;
    return value;
}

const Type* Analyzer::namedClassValue(const Node* name, const Type* classType)
{
    if (!isReceivingClass(name)) {
        return canonical(classType)->classInfo->isAbstract() ? types_.classObject() : classValueOf(classType);
    }
    context_.message->selfAsValue = true;
    return classValueOf(classType);
}

// `File` and `Library` understand class-side messages of their own kind, which a value couldn't be sent.
const Type* Analyzer::classValueOf(const Type* classType) const
{
    const ClassInfo* info = canonical(classType)->classInfo;
    return info == model_.fileClass || info == model_.libraryClass || info->isProtocol ? types_.classObject() : types_.classOf(classType);
}

const Type* Analyzer::checkIntegerLiteral(const IntegerLiteral* literal, const Type* expected)
{
    expected = literalExpectation(expected, false);
    const Type* target = nullptr;
    if (!literal->suffix.empty()) {
        const std::string& s = literal->suffix;
        if (s == "i128" || s == "u128") {
            unsupported(literal, "128-bit integers", "a later phase");
            return types_.error();
        }
        uint32_t bits = static_cast<uint32_t>(std::stoul(s.substr(1)));
        target = types_.integer(bits, s[0] == 'i');
    }
    else if (isInteger(expected) || (isSubrange(expected) && isInteger(expected->inner))) {
        target = expected;
    }
    else if (isReal(expected)) {
        return expected;
    }
    else {
        target = types_.int32();
    }
    if (!integerFits(literal->value, literal->negative, target)) {
        std::string message = "the integer literal " + literal->text + " doesn't fit in '" + typeName(target) + "'";
        if (literal->suffix.empty() && !isInteger(expected)) {
            message += "; give it a type with a suffix such as 10u64 or a typed declaration";
        }
        error(literal, "sema.literalOutOfRange", message);
    }
    return target;
}

const Type* Analyzer::checkRealLiteral(const RealLiteral* literal, const Type* expected)
{
    expected = literalExpectation(expected, true);
    if (!literal->suffix.empty()) {
        return types_.real(literal->suffix == "r32" ? 32 : 64);
    }
    if (isReal(expected)) {
        return expected;
    }
    if (isInteger(expected)) {
        error(literal, "sema.typeMismatch",
              "a real literal can't be used as '" + typeName(expected) + "'; convert it with " + conversionHint(types_.real64(), expected));
        return types_.error();
    }
    return types_.real64();
}

// A use of a bare-literal constant: typed by its context exactly as the literal would be,
// the value checked against that type here.
const Type* Analyzer::checkLiteralConstant(const Identifier* identifier, ConstantInfo* constant, const Type* expected)
{
    lookupName(identifier->name, identifier->range);   // reports a name that two imports declare
    checkConstant(constant);
    model_.constantRefs[identifier->id] = constant;
    checkPrivateUse(identifier->range, Declaration{.constant = constant, .origin = &constant->origin});
    if (context_.message != nullptr) {
        context_.message->constantsUsed.push_back(constant);
    }
    if (constant->type == types_.error()) {
        return constant->type;
    }
    const Node* value = literalConstantValue(constant);
    bool negated = false;
    if (auto unary = nodeCast<UnarySend>(value)) {
        negated = true;
        value = unary->receiver;
    }
    if (nodeCast<RealLiteral>(value) != nullptr) {
        const Type* wanted = literalExpectation(expected, true);
        return isReal(wanted) ? wanted : constant->type;
    }
    auto literal = static_cast<const IntegerLiteral*>(value);
    bool negative = literal->negative != negated;
    const Type* wanted = literalExpectation(expected, false);
    if (isReal(wanted)) {
        return wanted;
    }
    if (!isInteger(wanted) && !(isSubrange(wanted) && isInteger(wanted->inner))) {
        return constant->type;
    }
    if (!integerFits(literal->value, negative, wanted)) {
        error(identifier, "sema.literalOutOfRange",
              "the constant " + constant->name + " (" + std::string(negative ? "-" : "") + std::to_string(literal->value) + ") doesn't fit in '" +
                  typeName(wanted) + "'");
    }
    return wanted;
}

const Type* Analyzer::checkIdentifier(const Identifier* identifier, const Type* expected)
{
    if (LocalInfo* local = lookupLocal(identifier->name)) {
        model_.localRefs[identifier->id] = local;
        if (local->type->kind == TypeKind::placeholder) {
            unsupported(identifier, "using a value of type '" + local->type->name + "'", "phase 5");
            return types_.error();
        }
        if (isErrorUnion(local->type) && identifier != errorCaseSubject_) {
            error(identifier, "sema.errorTypes",
                  "'" + identifier->name + "' can be " + errorTypeList(local->type) + " here; tell them apart with 'case " + identifier->name + " of { " +
                      typeName(local->type->enumInfo->members.front().payload) + ": { … } … }'");
            return types_.error();
        }
        return readLocal(identifier, local, expected);
    }
    if (const FieldInfo* field = selfField(identifier->name)) {
        lookupLocal("self");
        model_.selfFieldRefs[identifier->id] = field;
        checkOutsideFieldName(identifier, field);
        checkMutexUse(identifier, field);
        refuseWindowsOnly(identifier->range, field);
        return field->type;
    }
    if (!model_.program.name.empty() && identifier->name == model_.program.name && lookupModule_ == nullptr) {
        return model_.program.type;
    }
    if (const ModuleInfo* module = visibleModule(identifier->name)) {
        return module->type;
    }
    Declaration declared = lookupName(identifier->name, identifier->range);
    if (declared.constant != nullptr) {
        return declarationValue(declared, identifier);
    }
    if (identifier->name == "compiler") {
        if (!context_.compileTime) {
            error(identifier, "sema.compilerOutsideCompileTime", "the 'compiler' object exists only in compile-time code ('@[compiletime]' blocks, expressions and messages)");
            return types_.error();
        }
        return types_.compilerObject();
    }
    if (!declared) {
        ensureBuiltinType(identifier->name, identifier);
        declared = lookupName(identifier->name);
    }
    if (declared) {
        return declarationValue(declared, identifier);
    }
    if (const Type* builtin = types_.builtin(identifier->name)) {
        return types_.metaOf(builtin);
    }
    if (identifier->name == "Target") {
        return types_.metaOf(types_.target());
    }
    if (resolveSpacePath(identifier->name)) {
        error(identifier, "sema.undeclared", "'" + identifier->name + "' is a namespace, not a value: name something in it, as in '" + identifier->name + ".Name'");
        return types_.error();
    }
    error(identifier, "sema.undeclared", "undeclared identifier '" + identifier->name + "'");
    return types_.error();
}

// A declaration used as a value: a constant's value, or a type as the receiver of
// class-side sends (`Point x: 1 y: 2`, `Color red`).
const Type* Analyzer::declarationValue(const Declaration& declared, const Node* node)
{
    noteName(node, declared);
    if (declared.generic != nullptr) {
        reportBareGeneric(node, *declared.generic);
        return types_.error();
    }
    if (ConstantInfo* constant = declared.constant) {
        checkConstant(constant);
        model_.constantRefs[node->id] = constant;
        if (context_.message != nullptr) {
            context_.message->constantsUsed.push_back(constant);
        }
        return constant->type;
    }
    if (declared.threadLocal != nullptr) {
        return useThreadLocal(node, declared.threadLocal);
    }
    if (declared.executor != nullptr) {
        return useExecutor(node, declared.executor);
    }
    if (declared.record != nullptr) {
        return types_.metaOf(declared.record->type);
    }
    if (declared.classInfo != nullptr) {
        return types_.metaOf(declared.classInfo->type);
    }
    if (declared.enumInfo != nullptr) {
        resolveEnum(declared.enumInfo);
        return types_.metaOf(declared.enumInfo->type);
    }
    const Type* type = resolveNamedType(declared.named);
    return type == types_.error() ? type : types_.metaOf(type);
}

const Type* Analyzer::checkFieldAccess(const FieldAccess* access)
{
    // `geometry.Point`, `net.Socket`, `io.net.LIMIT`, `kernel.mm`: a name qualified by a
    // module or a namespace (design §11.5a), unless the chain starts at a variable or field.
    std::string prefix = dottedName(access->receiver);
    std::string root = prefix.substr(0, prefix.find('.'));
    if (!prefix.empty() && lookupLocal(root) == nullptr && selfField(root) == nullptr &&
        (model_.program.name.empty() || root != model_.program.name || lookupModule_ != nullptr)) {
        std::string path = prefix + "." + access->field;
        if (const ModuleInfo* module = visibleModule(path)) {
            return module->type;
        }
        if (std::optional<SpaceTarget> target = resolveSpacePath(prefix)) {
            if (auto identifier = nodeCast<Identifier>(access->receiver); identifier != nullptr && target->space.empty() && target->module != nullptr) {
                remember(identifier, target->module->type);
            }
            if (Declaration declared = lookupName(path)) {
                return declarationValue(declared, access);
            }
            std::string owner = target->module != nullptr && target->space.empty() ? "module '" + target->module->name + "'" : "namespace '" + prefix + "'";
            error(access->fieldRange, "sema.unknownMember",
                  owner + " has no '" + access->field + "'" + (target->module != nullptr ? " in its interface" : ""));
            return types_.error();
        }
    }
    bool writing = unionWriteTarget_ == access;
    unionWriteTarget_ = writing && access->receiver->kind == NodeKind::fieldAccess ? access->receiver : nullptr;
    const Type* receiver = check(access->receiver, nullptr);
    unionWriteTarget_ = nullptr;
    if (receiver == types_.error()) {
        return types_.error();
    }
    if (isClass(receiver) && !receiver->classInfo->isProtocol) {
        const FieldInfo* field = receiver->classInfo->field(access->field);
        if (field == nullptr) {
            error(access->fieldRange, "sema.unknownField", "'" + receiver->name + "' has no field '" + access->field + "'");
            return types_.error();
        }
        if (!canAccessField(field, access->receiver)) {
            auto named = nodeCast<Identifier>(access->receiver);
            const std::string accessor = (named != nullptr ? named->name + " " : "") + access->field;
            error(access->fieldRange, "sema.privateField",
                  "'." + access->field + "' reaches a field of '" + field->owner->name + "' only inside that class" +
                      privateReach(field->owner) + (field->isPublic ? "; use the accessor instead: '" + accessor + "'" : ""));
            return types_.error();
        }
        if (receiver->classInfo->isShareable && !insideShareable(access->receiver, receiver->classInfo)) {
            error(access->fieldRange, "sema.shareableField",
                  "'" + receiver->classInfo->name + "' is @[shareable], so another task may be inside it; only its own messages reach '" +
                      access->field + "' with '.' on 'self'. Send it a message instead, which takes its turn");
            return types_.error();
        }
        model_.fieldRefs[access->id] = field;
        checkMutexUse(access, field);
        refuseWindowsOnly(access->fieldRange, field);
        return field->type;
    }
    // `p.x`: the field of the record a pointer points at, reached without loading the rest.
    if (isPointer(receiver)) {
        const Type* pointee = canonical(receiver)->inner;
        if (pointee->kind != TypeKind::record) {
            error(access->fieldRange, "sema.notARecord",
                  "'." + access->field + "' through a pointer needs a pointer to a record, but this points at a '" + typeName(pointee) + "'");
            return types_.error();
        }
        if (!requireUnsafe(access, "'." + access->field + "' through a pointer")) {
            return types_.error();
        }
        receiver = pointee;
    }
    if (receiver->kind != TypeKind::record) {
        error(access->fieldRange, "sema.notARecord", "'." + access->field + "' needs a record, but this is a '" + typeName(receiver) + "'");
        return types_.error();
    }
    const FieldInfo* field = receiver->record->field(access->field);
    if (field == nullptr && receiver->record->isTuple) {
        error(access->fieldRange, "sema.unknownField",
              receiver->record->labelled ? "the tuple '" + receiver->name + "' has no element '" + access->field + "'"
                                         : "the elements of '" + receiver->name + "' have no names; take it apart with '[a, b] := …' or name them in its type");
        return types_.error();
    }
    if (field == nullptr) {
        error(access->fieldRange, "sema.unknownField", "record '" + receiver->name + "' has no field '" + access->field + "'");
        return types_.error();
    }
    if (receiver->record->isUnion && !writing &&
        !requireUnsafe(access, "reading '." + access->field + "' of the @[union] '" + receiver->name + "'",
                       "reinterprets bytes that any of its fields may have written")) {
        return types_.error();
    }
    model_.fieldRefs[access->id] = field;
    return field->type;
}

const Type* Analyzer::checkUnionConstructor(const KeywordSend* send, const RecordInfo* record, SourceRange selectorRange)
{
    const std::string& selector = send->selector;
    const FieldInfo* field = send->arguments.size() == 1 ? record->field(selector.substr(0, selector.size() - 1)) : nullptr;
    if (field == nullptr) {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage",
              "a @[union] is created from one of its fields, the rest of its bytes zero" +
                  (record->fields.empty() ? std::string() : ": '" + record->name + " " + record->fields[0].name + ": …'"));
        return types_.error();
    }
    checkArgument(send->arguments[0], field->type);
    addSend(send, SendKind::recordConstructor, selector, nullptr, record->type);
    model_.sends[send->id].record = record;
    model_.sends[send->id].field = field;
    return record->type;
}

const Type* Analyzer::checkUnary(const UnarySend* send, const Type* expected)
{
    if (send->receiver->kind == NodeKind::superExpr) {
        return checkInstanceSend(send, send->receiver, nullptr, send->selector, {}, send->selectorRange);
    }
    // An address literal is a uintptr: `0xFEE00000 asPointer`.
    // A port literal is a uint16: `0x3F8 asPort`.
    bool literal = send->receiver->kind == NodeKind::integerLiteral;
    bool address = send->selector == "asPointer" && literal;
    bool portNumber = send->selector == "asPort" && literal;
    readReceiver_ = send->receiver;
    readSelector_ = &send->selector;
    const Type* receiver = check(send->receiver, address ? types_.integer(64, false) : portNumber ? types_.integer(16, false) : nullptr);
    if (receiver == types_.error()) {
        return types_.error();
    }
    const std::string& selector = send->selector;
    if (const Type* result = checkBlankSend(send, receiver, selector, {}, send->selectorRange)) {
        return result;
    }
    if (selector == "meta") {
        return checkMeta(send, receiver);
    }
    if (receiver->kind == TypeKind::metaInfo) {
        return checkMetaQuery(send, receiver);
    }
    if (const Type* result = checkExtensionSend(send, receiver, selector, {}, send->selectorRange)) {
        return result;
    }
    if (const Type* result = checkStep(send, receiver, selector, {})) {
        return result;
    }
    if (const Type* result = checkPortUnary(send, receiver, expected)) {
        return result;
    }
    if (const Type* result = checkTargetSend(send, receiver, selector, {}, send->selectorRange)) {
        return result;
    }
    if (const Type* result = checkIoUnary(send, receiver)) {
        return result;
    }
    if (const Type* result = checkTaskUnary(send, receiver)) {
        return result;
    }
    if (const Type* result = checkLockUnary(send, receiver)) {
        return result;
    }
    if (const Type* result = checkClassValueSend(send, receiver, selector, {}, send->selectorRange)) {
        return result;
    }
    if (const Type* result = checkReflectionUnary(send, receiver, expected)) {
        return result;
    }
    if (const Type* result = checkPointerUnary(send, receiver, expected)) {
        return result;
    }
    if (isOptional(receiver) && isCFunction(canonical(receiver)->inner) && (selector == "run" || selector == "value")) {
        if (selector == "value") {
            reportOldValue(send, receiver);
        }
        return checkCFunctionInvoke(send, canonical(canonical(receiver)->inner), {});
    }
    if (isClass(receiver) || isOptional(receiver)) {
        return checkInstanceSend(send, send->receiver, receiver, selector, {}, send->selectorRange);
    }
    if (receiver->kind == TypeKind::meta && isClass(receiver->instance)) {
        return checkClassSideSend(send, send->receiver, receiver->instance->classInfo, selector, {}, send->selectorRange);
    }
    if ((isBlock(receiver) || isCFunction(receiver)) && (selector == "run" || selector == "value")) {
        if (selector == "value") {
            reportOldValue(send, receiver);
        }
        if (isBlock(receiver)) {
            return checkBlockInvoke(send, receiver, {}, expected);
        }
        return checkCFunctionInvoke(send, canonical(receiver), {});
    }
    if (receiver->kind == TypeKind::meta && receiver->program != nullptr) {
        auto it = receiver->program->bySelector.find(selector);
        if (it == receiver->program->bySelector.end()) {
            error(send->selectorRange, "sema.unknownMessage", "'" + receiver->name + "' has no message '" + selector + "'");
            return types_.error();
        }
        ensureChecked(it->second);
        noteCall(send, it->second);
        const Type* result = sentType(send, it->second);
        addSend(send, SendKind::staticCall, selector, nullptr, result);
        model_.sends[send->id].target = it->second;
        return noteFailingSend(send, it->second, result);
    }
    receiver = canonical(receiver);
    if (receiver->kind == TypeKind::meta && receiver->instance != nullptr) {
        if (const Type* result = checkMetaUnary(send, receiver)) {
            return result;
        }
    }
    if (const Type* result = checkVectorUnary(send, receiver)) {
        return result;
    }
    if (const Type* result = checkValueUnary(send, receiver)) {
        return result;
    }
    if (isString(receiver) || isStringView(receiver) || receiver->kind == TypeKind::character || selector == "printString") {
        if (const Type* result = checkStringUnary(send, receiver)) {
            return result;
        }
    }
    if (isDynamicContainer(receiver) || receiver->kind == TypeKind::fixedArray || receiver->kind == TypeKind::set) {
        if (const Type* result = checkContainerUnary(send, receiver)) {
            return result;
        }
    }
    if (isSubrange(receiver) && isInteger(receiver->inner)) {
        receiver = receiver->inner;
    }
    if (isNumeric(receiver) || receiver == types_.boolType()) {
        if (const Type* result = checkCoreSend(send, receiver, selector)) {
            return result;
        }
    }
    if (isInteger(receiver) && selector == "negated") {
        error(send->selectorRange, "sema.unsignedNegate", "an unsigned '" + receiver->name + "' can't be negated");
        return types_.error();
    }
    if (isInteger(receiver) && selector == "sqrt") {
        error(send->selectorRange, "sema.typeMismatch", "'sqrt' takes a real, not '" + receiver->name + "'; convert it first with 'asReal64'");
        return types_.error();
    }
    if (receiver == types_.boolType() && selector == "not") {
        if (!importing() && oldValueReported_.insert(send).second) {
            diagnostics_.error(send->selectorRange, "sema.oldNot", "a bool is negated with 'isFalse' ('done isFalse'), not 'not'",
                               {FixIt{send->selectorRange, "isFalse"}});
        }
        addSend(send, SendKind::boolNot, selector, receiver, receiver);
        return receiver;
    }
    if (receiver->kind == TypeKind::meta && receiver->instance != nullptr && receiver->instance->kind == TypeKind::record &&
        selector == "new") {
        error(send->selectorRange, "sema.unknownMessage",
              "records aren't created with 'new': declare 'p: " + receiver->instance->name + ";' or use '" +
                  receiver->instance->name + " " + receiver->instance->record->constructorSelector() + " …'");
        return types_.error();
    }
    if (const FieldInfo* field = requiredField(receiver, selector)) {
        addSend(send, SendKind::fieldGet, selector, receiver, field->type);
        model_.sends[send->id].record = receiver->record;
        model_.sends[send->id].field = field;
        return field->type;
    }
    error(send->selectorRange, "sema.unknownMessage", "'" + typeName(receiver) + "' doesn't understand '" + selector + "'");
    return types_.error();
}

// A binary send looks at its receiver to choose what the operator means, then checks both
// operands with what it learned. Without this, a chain of n operators would take 2^n checks.
const Type* Analyzer::checkOperand(const Node* node, const Type* expected)
{
    OperandChecks* checks = operandChecks_;
    if (checks == nullptr) {
        return check(node, expected);
    }
    auto known = checks->find(node);
    if (known != checks->end() && known->second.first == expected) {
        return known->second.second;
    }
    // Only a chain of operators shares results: other operands can hold blocks, which are
    // checked again as their types are inferred.
    operandChecks_ = node->kind == NodeKind::binarySend ? checks : nullptr;
    const Type* type = check(node, expected);
    operandChecks_ = checks;
    (*checks)[node] = {expected, type};
    return type;
}

const Type* Analyzer::checkOperandPair(const Node* lhs, const Node* rhs, const Type* expected, const char* what, const Node* site)
{
    const Type* left = nullptr;
    const Type* right = nullptr;
    bool leftUntyped = isUntypedLiteral(lhs);
    bool rightUntyped = isUntypedLiteral(rhs);
    // A literal next to a vector is one of its lanes: `0.5 * v` on a real32x4 is a real32.
    auto laneOf = [](const Type* type) { return isVector(type) ? canonical(type)->inner : type; };
    auto literalHint = [&](const Type* other) {
        return isNumeric(decay(other)) ? decay(other) : isVector(other) ? canonical(other)->inner : laneOf(expected);
    };
    if (leftUntyped && !rightUntyped) {
        right = checkOperand(rhs, expected);
        left = checkOperand(lhs, literalHint(right));
    }
    else if (rightUntyped && !leftUntyped) {
        left = checkOperand(lhs, expected);
        right = checkOperand(rhs, literalHint(left));
    }
    else if (leftUntyped && rightUntyped) {
        left = checkOperand(lhs, laneOf(expected));
        right = checkOperand(rhs, literalHint(left));
    }
    else {
        left = checkOperand(lhs, nullptr);
        right = checkOperand(rhs, nullptr);
    }
    if (left == types_.error() || right == types_.error()) {
        return types_.error();
    }
    if (isVector(left) || isVector(right)) {
        return vectorOperands(left, right, what, site);
    }
    const Type* common = commonType(decay(left), decay(right));
    if (common == nullptr || !isValueType(common) || isBlock(common)) {
        std::string message = std::string("mismatched types in ") + what + ": '" + typeName(left) + "' and '" + typeName(right) + "'";
        if (isNumeric(left) && isNumeric(right)) {
            message += "; convert one side explicitly, for example with " + conversionHint(right, left);
        }
        error(site, "sema.typeMismatch", message);
        return types_.error();
    }
    return common;
}

const Type* Analyzer::checkBinary(const BinarySend* send, const Type* expected)
{
    if (operandChecks_ != nullptr) {
        return checkOperator(send, expected);
    }
    OperandChecks checks;
    operandChecks_ = &checks;
    const Type* type = checkOperator(send, expected);
    operandChecks_ = nullptr;
    return type;
}

const Type* Analyzer::checkOperator(const BinarySend* send, const Type* expected)
{
    const std::string& op = send->selector;
    // `and`, `or`, `xor` are logical on bools and bitwise on integers (as in Pascal).
    bool integerOperands = isInteger(canonical(expected)) || isUntypedLiteral(send->receiver);
    if (isBitwiseOperator(op) && !integerOperands) {
        const Type* left = checkOperand(send->receiver, expected == types_.boolType() ? expected : nullptr);
        integerOperands = isInteger(canonical(left));
        if (!integerOperands) {
            const Type* right = checkLogical(send, op);
            if ((left != types_.boolType() && left != types_.error()) || (right != types_.boolType() && right != types_.error())) {
                error(send->selectorRange, "sema.typeMismatch",
                      "'" + op + "' needs two bools, or two integers for the bitwise operation; parenthesise a comparison: '(a " + op + " b) = 0'");
                return types_.error();
            }
            return checkCoreOperator(send, types_.boolType());
        }
    }

    if (op == "shl" || op == "shr") {
        const Type* value = check(send->receiver, isInteger(expected) ? expected : nullptr);
        const Type* amount = check(send->argument, isUntypedLiteral(send->argument) && isInteger(value) ? value : nullptr);
        if (value == types_.error() || amount == types_.error()) {
            return types_.error();
        }
        if (!isInteger(value) || !isInteger(amount)) {
            error(send->selectorRange, "sema.unknownMessage", "'" + op + "' needs an integer value and an integer shift amount");
            return types_.error();
        }
        return checkCoreOperator(send, value);
    }

    if (send->receiver->kind == NodeKind::superExpr) {
        return checkInstanceSend(send, send->receiver, nullptr, op, {send->argument}, send->selectorRange);
    }
    if (!isUntypedLiteral(send->receiver)) {
        // `x <> nil` on a narrowed `x` still compares the optional.
        const Node* savedRead = unnarrowedRead_;
        if (op == "=" || op == "<>") {
            if (send->argument->kind == NodeKind::nilLiteral) {
                unnarrowedRead_ = send->receiver;
            }
            else if (send->receiver->kind == NodeKind::nilLiteral) {
                unnarrowedRead_ = send->argument;
            }
        }
        readReceiver_ = send->receiver;
        readSelector_ = &op;
        const Type* left = checkOperand(send->receiver, nullptr);
        if ((op == "=" || op == "<>") && (isReference(left) || isNonNullWord(left) || isOptional(left) || left->kind == TypeKind::nilType)) {
            const Type* result = checkReferenceComparison(send, left);
            unnarrowedRead_ = savedRead;
            return result;
        }
        unnarrowedRead_ = savedRead;
        if (left == types_.error()) {
            check(send->argument, nullptr);
            return types_.error();
        }
        if (const Type* result = checkBlankSend(send, left, op, {send->argument}, send->selectorRange)) {
            return result;
        }
        if (canonical(left)->kind == TypeKind::classObject) {
            return checkClassObjectBinary(send);
        }
        if (isBitSet(canonical(left))) {
            return checkBitSetBinary(send, canonical(left));
        }
        if (isPayloadEnum(canonical(left))) {
            return checkPayloadEnumBinary(send, canonical(left));
        }
        if (isTuple(left)) {
            return checkTupleBinary(send, canonical(left));
        }
        if (isString(left) || left->kind == TypeKind::character || isDynamicContainer(left)) {
            return checkStringBinary(send, canonical(left));
        }
        if (isClass(left) || isOptional(left)) {
            return checkInstanceSend(send, send->receiver, left, op, {send->argument}, send->selectorRange);
        }
    }

    bool comparison = isComparisonOperator(op);
    if (!comparison && !isArithmeticOperator(op) && !isBitwiseOperator(op)) {
        check(send->receiver, nullptr);
        check(send->argument, nullptr);
        error(send->selectorRange, "sema.unknownMessage", "there is no binary operator '" + op + "'");
        return types_.error();
    }
    const Type* common = checkOperandPair(send->receiver, send->argument, comparison ? nullptr : expected,
                                          ("'" + op + "'").c_str(), send);
    if (common == types_.error()) {
        return types_.error();
    }
    if (isNumeric(common) || common == types_.boolType()) {
        if (const Type* result = checkCoreSend(send, common, op)) {
            return result;
        }
    }
    if (comparison) {
        if (!isEnum(common)) {
            if (common->kind == TypeKind::record) {
                unsupported(send, "comparing records", "a later phase");
            }
            else {
                error(send->selectorRange, "sema.unknownMessage", "'" + typeName(common) + "' values can't be compared with '" + op + "'");
            }
            return types_.error();
        }
        addSend(send, SendKind::comparison, op, common, types_.boolType());
        return types_.boolType();
    }
    if (isBitwiseOperator(op)) {
        error(send->selectorRange, "sema.unknownMessage", "'" + op + "' needs integer operands, not '" + typeName(common) + "'");
        return types_.error();
    }
    if (!isNumeric(common) && !isVector(common)) {
        error(send->selectorRange, "sema.unknownMessage", "'" + op + "' needs numeric operands, not '" + typeName(common) + "'");
        return types_.error();
    }
    if (op == "%" && isFloating(common)) {
        unsupported(send, "'%' on real numbers", "a later phase");
        return types_.error();
    }
    addSend(send, SendKind::arithmetic, op, common, common);
    return common;
}

void Analyzer::checkArgument(const Node* argument, const Type* parameterType)
{
    const Type* type = check(argument, parameterType);
    requireAssignable(argument, type, parameterType, "pass");
}

const Type* Analyzer::checkKeywordSend(const KeywordSend* send, const Type* expected)
{
    if (send->failureHandler) {
        return checkFailureClause(send);
    }
    const std::string& selector = send->selector;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    if (send->receiver->kind == NodeKind::superExpr) {
        if (isSetterSelector(selector)) {
            refuseContractChange(send, nullptr, selector);
        }
        return checkInstanceSend(send, send->receiver, nullptr, selector, send->arguments, selectorRange);
    }
    if (auto check = nodeCast<Identifier>(send->receiver);
        check != nullptr && check->name == "check" && (selector == "that:" || selector == "that:because:") && lookupLocal("check") == nullptr) {
        return checkContractCheck(send);
    }
    if (selector == "context:" && send->receiver->kind == NodeKind::blockLiteral) {
        return checkBlockContext(send, expected);
    }
    // `totals use: { … }`: the one place a @[mutex] field may be named.
    if (selector == "use:" || selector == "waitUntil:then:") {
        mutexReceivers_.insert(send->receiver);
    }
    if (selector == "supports:" && reportLooseSupports(send)) {
        return types_.error();
    }
    readReceiver_ = send->receiver;
    readSelector_ = &selector;
    const Type* receiver = check(send->receiver, nullptr);
    if (receiver == types_.error()) {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        return types_.error();
    }
    if (const Type* result = checkBlankSend(send, receiver, selector, send->arguments, selectorRange)) {
        return result;
    }
    if (receiver->kind == TypeKind::compilerObject) {
        return checkCompilerSend(send);
    }
    // An extension's setter on a value is checked with the place it changes.
    if (isSetterSelector(selector) && (isClass(receiver) || receiver->kind == TypeKind::meta || isPointer(receiver) || isPort(receiver))) {
        refuseContractChange(send, nullptr, selector);
    }
    if (const Type* result = checkLockKeyword(send, receiver, expected)) {
        return result;
    }
    if (selector == "supports:") {
        if (const Type* result = checkSupports(send, receiver)) {
            return result;
        }
    }
    if (const Type* result = checkExtensionSend(send, receiver, selector, send->arguments, selectorRange)) {
        return result;
    }
    if (const Type* result = checkStep(send, receiver, selector, send->arguments)) {
        return result;
    }
    if (const Type* result = checkPortKeyword(send, receiver)) {
        return result;
    }
    if (const Type* result = checkTargetSend(send, receiver, selector, send->arguments, selectorRange)) {
        return result;
    }
    if (const Type* result = checkIoKeyword(send, receiver)) {
        return result;
    }
    if (const Type* result = checkTaskKeyword(send, receiver, expected)) {
        return result;
    }
    if (const Type* result = checkPointerKeyword(send, receiver)) {
        return result;
    }
    if (receiver->kind == TypeKind::meta && receiver->instance != nullptr && receiver->instance->kind == TypeKind::classObject) {
        return checkClassNamed(send);
    }
    if (const Type* result = checkClassValueSend(send, receiver, selector, send->arguments, selectorRange)) {
        return result;
    }
    if (canonical(receiver)->kind == TypeKind::classObject) {
        return checkClassObjectKeyword(send, receiver, expected);
    }
    if (isOptional(receiver) && (selector == "ifNil:" || selector == "ifNotNil:" || selector == "ifNil:ifNotNil:" ||
                                 selector == "ifNotNil:ifNil:")) {
        return checkInlinedIfNil(send, receiver, expected);
    }
    // `table.draw run: …` on a `cFunction { … }?` field: called directly, trapping on nil.
    if (isOptional(receiver) && isCFunction(canonical(receiver)->inner) && (selector == "run:" || valueSelectorArity(selector) > 0)) {
        const Type* cFunction = canonical(canonical(receiver)->inner);
        std::vector<Node*> arguments = send->arguments;
        if (selector != "run:") {
            reportOldValue(send, receiver);
        }
        else if (!runArguments(send, cFunction, arguments)) {
            return types_.error();
        }
        return checkCFunctionInvoke(send, cFunction, arguments);
    }
    if (isClass(receiver) || isOptional(receiver)) {
        return checkInstanceSend(send, send->receiver, receiver, selector, send->arguments, selectorRange);
    }
    receiver = canonical(receiver);
    if (const Type* result = checkVectorKeyword(send, receiver)) {
        return result;
    }
    if (receiver->kind == TypeKind::meta && receiver->instance != nullptr && !isClass(receiver->instance) &&
        receiver->instance->kind != TypeKind::record) {
        if (const Type* result = checkMetaKeyword(send, receiver, expected)) {
            return result;
        }
    }
    if (const Type* result = checkValueKeyword(send, receiver, expected)) {
        return result;
    }
    if (isString(receiver) || isStringView(receiver) || receiver->kind == TypeKind::character) {
        if (const Type* result = checkStringKeyword(send, receiver, expected)) {
            return result;
        }
    }
    if (isDynamicContainer(receiver) || receiver->kind == TypeKind::fixedArray || receiver->kind == TypeKind::set) {
        if (const Type* result = checkContainerKeyword(send, receiver, expected)) {
            return result;
        }
    }
    if (isSubrange(receiver) && isInteger(receiver->inner)) {
        receiver = receiver->inner;
    }
    if (receiver->kind == TypeKind::meta && isClass(receiver->instance)) {
        return checkClassSideSend(send, send->receiver, receiver->instance->classInfo, selector, send->arguments, selectorRange);
    }

    if (receiver == types_.boolType() &&
        (selector == "ifTrue:" || selector == "ifFalse:" || selector == "ifTrue:ifFalse:" || selector == "ifFalse:ifTrue:")) {
        return checkInlinedIf(send, expected);
    }
    if (isInteger(receiver) && selector == "to:do:") {
        return checkInlinedToDo(send);
    }
    if (isInteger(receiver) && selector == "timesRepeat:") {
        return checkInlinedTimesRepeat(send, receiver);
    }
    // `area width: 3 height: 4` on a `{ width: int32, height: int32 -> int32 }` (D18).
    if (isBlock(receiver) && !receiver->labels.empty() && selector == labelSelector(receiver->labels)) {
        return checkBlockInvoke(send, receiver, send->arguments, expected);
    }
    if ((isBlock(receiver) || isCFunction(receiver)) && (selector == "run:" || valueSelectorArity(selector) > 0)) {
        std::vector<Node*> arguments = send->arguments;
        if (selector != "run:") {
            reportOldValue(send, receiver);
        }
        else if (!runArguments(send, receiver, arguments)) {
            return types_.error();
        }
        if (isBlock(receiver)) {
            return checkBlockInvoke(send, receiver, arguments, expected);
        }
        return checkCFunctionInvoke(send, receiver, arguments);
    }

    if (receiver->kind == TypeKind::meta && receiver->program != nullptr) {
        const ProgramInfo* program = receiver->program;
        auto checkProgramSend = [&](const std::string& sent, const std::vector<Node*>& arguments) -> const Type* {
            MessageInfo* target = program->bySelector.at(sent);
            ensureChecked(target);
            noteCall(send, target);
            for (size_t i = 0; i < arguments.size(); ++i) {
                const Type* parameterType = target->params[i]->type;
                if (isBlock(parameterType) && parameterType->pending) {
                    error(arguments[i], "sema.cannotInferBlock",
                          "the block parameter '" + target->params[i]->name + "' of '" + target->selector +
                              "' is still being inferred (the messages call each other); write its type, such as 'block { T -> R }'");
                    check(arguments[i], nullptr);
                    continue;
                }
                checkArgument(arguments[i], parameterType);
            }
            const Type* result = sentType(send, target);
            addSend(send, SendKind::staticCall, sent, nullptr, result);
            model_.sends[send->id].target = target;
            return noteFailingSend(send, target, result);
        };
        if (program->bySelector.count(selector) == 0) {
            for (const Node* argument : send->arguments) {
                check(argument, nullptr);
            }
            error(selectorRange, "sema.unknownMessage", "'" + receiver->name + "' has no message '" + selector + "'");
            return types_.error();
        }
        return checkProgramSend(selector, send->arguments);
    }

    if (receiver->kind == TypeKind::meta && receiver->instance != nullptr && receiver->instance->kind == TypeKind::record) {
        const RecordInfo* record = receiver->instance->record;
        if (record->isUnion) {
            return checkUnionConstructor(send, record, selectorRange);
        }
        if (selector != record->constructorSelector()) {
            for (const Node* argument : send->arguments) {
                check(argument, nullptr);
            }
            error(selectorRange, "sema.unknownMessage",
                  "to create a '" + record->name + "' give every field in order: '" + record->name + " " + record->constructorSelector() + " …'");
            return types_.error();
        }
        for (size_t i = 0; i < send->arguments.size(); ++i) {
            checkArgument(send->arguments[i], record->fields[i].type);
            checkBitFieldLiteral(send->arguments[i], &record->fields[i]);
        }
        addSend(send, SendKind::recordConstructor, selector, nullptr, record->type);
        model_.sends[send->id].record = record;
        return record->type;
    }

    // Every keyword message of a number takes one of its own type, and an integer declares them all.
    if (isNumeric(receiver) && model_.coreMessage(types_.int64(), selector) != nullptr) {
        const Type* argumentType = check(send->arguments[0], receiver);
        if (argumentType == types_.error()) {
            return types_.error();
        }
        const Type* common = commonType(receiver, argumentType);
        if (common == nullptr) {
            error(send, "sema.typeMismatch",
                  "mismatched types for '" + selector + "': '" + typeName(receiver) + "' and '" + typeName(argumentType) + "'");
            return types_.error();
        }
        if (const Type* result = checkCoreSend(send, common, selector)) {
            return result;
        }
        error(selectorRange, "sema.unknownMessage", "'" + selector + "' needs integer operands");
        return types_.error();
    }

    for (const Node* argument : send->arguments) {
        check(argument, nullptr);
    }
    if (selector == "to:" && isInteger(receiver)) {
        error(send, "sema.intervalOutsideFor", "an interval 'a to: b' can only be the iterable of a 'for' loop for now");
        return types_.error();
    }
    error(selectorRange, "sema.unknownMessage", "'" + typeName(receiver) + "' doesn't understand '" + selector + "'");
    return types_.error();
}

// ---------------------------------------------------------------------------
// blocks

BlockInfo* Analyzer::newBlockInfo(const BlockLiteral* literal, bool inlined)
{
    auto info = std::make_unique<BlockInfo>();
    info->node = literal;
    info->inlined = inlined;
    info->parent = context_.block;
    if (inlined) {
        beginBranch();
    }
    BlockInfo* raw = info.get();
    model_.blocks[literal->id] = raw;
    model_.blockInfos.push_back(std::move(info));
    return raw;
}

// A block's value is its last statement, when that's an expression with a value.
const Type* Analyzer::checkBlockValue(const std::vector<Node*>& statements, const Type* expected, bool hasExpectation)
{
    if (statements.empty()) {
        return types_.voidType();
    }
    auto last = nodeCast<ExpressionStmt>(statements.back());
    const std::vector<Node*>* saved = std::exchange(context_.statements, &statements);
    for (size_t i = 0; i + 1 < statements.size(); ++i) {
        checkStatement(statements[i]);
    }
    if (last == nullptr) {
        checkStatement(statements.back());
    }
    context_.statements = saved;
    if (last == nullptr) {
        if (hasExpectation && expected != nullptr && expected != types_.voidType() && !alwaysReturns(statements)) {
            error(statements.back(), "sema.missingBlockValue",
                  "this block must produce a '" + typeName(expected) + "'; end it with an expression or a 'return'");
        }
        return types_.voidType();
    }
    bool wantsValue = hasExpectation && expected != nullptr && expected != types_.voidType();
    blockValueExpression_ = last->expression;
    const Type* type = check(last->expression, wantsValue || isValueType(expected) ? expected : nullptr);
    if (wantsValue) {
        requireAssignable(last->expression, type, expected, "produce");
        return expected;
    }
    if (hasExpectation) {
        return types_.voidType();
    }
    // `{ nil }` where an optional is wanted (`ifFailed { nil }`, `ifTrue: { nil }`) produces that optional.
    if (type == types_.nilType() && expected != nullptr && canonical(expected)->kind == TypeKind::optional) {
        return expected;
    }
    return isValueType(type) ? type : types_.voidType();
}

const Type* Analyzer::checkBlockLiteral(const BlockLiteral* block, const Type* expected)
{
    // The code around says what it takes, and asks what it gives.
    const bool isShape = expected != nullptr && expected == blockShape_;
    const bool infersResult = isShape && expected->result == nullptr;
    BlockInfo* info = newBlockInfo(block, false);
    info->symbolName = context_.message->symbolName + ".block" + std::to_string(++blockCounter_);
    if (auto forDo = forDoLiterals_.find(block); forDo != forDoLiterals_.end()) {
        return checkForDoBody(block, info, expected, forDo->second);
    }
    if (expected != nullptr && expected->params.size() != block->params.size()) {
        error(block, "sema.blockArity",
              "this block takes " + std::to_string(block->params.size()) + " argument(s) but '" + typeName(expected) + "' takes " +
                  std::to_string(expected->params.size()));
        expected = nullptr;
    }

    FunctionContext savedContext = context_;
    auto savedScopes = scopes_.size();
    context_.block = info;
    context_.locals = &info->locals;
    std::vector<std::pair<const Node*, const Type*>> returns;
    std::vector<LocalInfo*> forDoResults;
    context_.returnsFromBlock = true;
    context_.blockResult = expected != nullptr && !infersResult ? (expected->result != nullptr ? expected->result : types_.voidType()) : nullptr;
    context_.blockReturns = &returns;
    context_.blockHint = nullptr;
    context_.forDoResults = &forDoResults;
    context_.loopDepth = 0;
    context_.inDefer = 0;
    context_.inlinedBlocks.clear();
    context_.branchStarts.clear();
    for (auto it = context_.narrowed.begin(); it != context_.narrowed.end();) {
        it = it->first->readOnly ? std::next(it) : context_.narrowed.erase(it);
    }
    pushScope(&block->statements);

    std::vector<const Type*> params;
    bool paramsOk = true;
    for (size_t i = 0; i < block->params.size(); ++i) {
        auto param = static_cast<const BlockParam*>(block->params[i]);
        const Type* declared = param->type != nullptr ? resolveType(param->type) : nullptr;
        const Type* fromContext = expected != nullptr ? expected->params[i] : nullptr;
        const Type* type = declared != nullptr ? declared : fromContext;
        if (declared != nullptr && fromContext != nullptr && declared != fromContext && declared != types_.error()) {
            error(param, "sema.typeMismatch",
                  "block parameter '" + param->name + "' is declared '" + typeName(declared) + "' but '" + typeName(fromContext) + "' is expected");
        }
        if (type == nullptr) {
            error(param, "sema.cannotInferBlock",
                  "the type of block parameter '" + param->name + "' can't be inferred here; write it as '[" + param->name + ": int32]'");
            type = types_.error();
        }
        paramsOk = paramsOk && type != types_.error();
        params.push_back(type);
        LocalInfo* local = declareLocal(param->name, type, param, param->range);
        local->isParameter = true;
        local->readOnly = true;
        info->params.push_back(local);
        model_.localRefs[param->id] = local;
    }

    checkStatements(block->statements);
    const Type* result = finishBlockResult(block, context_.blockResult, infersResult, returns, "must give a value");
    for (LocalInfo* local : forDoResults) {
        local->type = result == types_.error() ? types_.voidType() : result;
    }

    popScope();
    scopes_.resize(savedScopes);
    scopeOwners_.resize(savedScopes);
    context_ = savedContext;
    closeClosure(block);

    if (!paramsOk || result == types_.error()) {
        info->type = types_.error();
        return types_.error();
    }
    info->type = expected != nullptr && !isShape ? expected : types_.block(std::move(params), result);
    return info->type;
}

// Checked as a block of the same shape; it must capture nothing, since a C
// function pointer has no environment. Code is never freed, so C may keep it.
const Type* Analyzer::checkCFunctionLiteral(const BlockLiteral* block, const Type* cFunction)
{
    const Type* type = checkBlockLiteral(block, types_.block(cFunction->params, cFunction->result));
    if (type == types_.error()) {
        return type;
    }
    auto info = const_cast<BlockInfo*>(model_.blockOf(block));
    if (!info->captures.empty()) {
        const std::string& name = info->captures.front()->name;
        error(block, "sema.cFunctionCaptures",
              "a C function is plain code with no environment, so this block can't use '" + name +
                  "' from the code around it; pass what it needs through its parameters (C APIs usually offer a context pointer)");
        return types_.error();
    }
    info->type = cFunction;
    model_.cFunctionBlocks.insert(info);
    return cFunction;
}

const Type* Analyzer::checkCFunctionInvoke(const Node* send, const Type* cFunction, const std::vector<Node*>& arguments)
{
    if (cFunction->params.size() != arguments.size()) {
        error(send, "sema.blockArity",
              "this C function takes " + std::to_string(cFunction->params.size()) + " argument(s), not " + std::to_string(arguments.size()));
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        return types_.error();
    }
    for (size_t i = 0; i < arguments.size(); ++i) {
        // A string for a `pointer to: uint16` (or uint8) parameter is converted at the call,
        // as for an import's string parameter: UTF-16 (or UTF-8), NUL-terminated.
        const Type* parameter = cFunction->params[i];
        if (cTextUnits(parameter) != 0) {
            const Type* type = check(arguments[i], parameter);
            bool optionalString = isOptional(type) && isString(canonical(type)->inner);
            if (isString(type) || optionalString) {
                if (optionalString && !isOptional(parameter)) {
                    error(arguments[i], "sema.typeMismatch", "this parameter is never null, so pass a 'string', not a 'string?'");
                }
                continue;
            }
            requireAssignable(arguments[i], type, parameter, "pass");
            continue;
        }
        checkArgument(arguments[i], parameter);
    }
    if (unsafeDepth_ == 0) {
        error(send, "sema.unsafeRequired",
              "a C function pointer may point anywhere, so calling it needs an unsafe region: 'unsafe msg', 'unsafe { … }' or "
              "'unsafe ( … )'");
    }
    addSend(send, SendKind::cFunctionInvoke, "run", cFunction, cFunction->result);
    model_.sends[send->id].arguments = arguments;
    return cFunction->result;
}

// Fills a bare `block` parameter's shape from a concrete block type it meets.
bool Analyzer::unify(const Type* pendingType, const Type* concrete, const Node* site)
{
    Type* pending = const_cast<Type*>(pendingType);
    if (concrete->pending) {
        error(site, "sema.cannotInferBlock", "two inferred blocks meet here; write the type of one, such as 'block { T -> R }'");
        return false;
    }
    if (pending->arityKnown && pending->params.size() != concrete->params.size()) {
        error(site, "sema.blockArity", "block arity mismatch: '" + typeName(concrete) + "'");
        return false;
    }
    if (!pending->arityKnown) {
        pending->params.assign(concrete->params.size(), nullptr);
        pending->arityKnown = true;
    }
    for (size_t i = 0; i < concrete->params.size(); ++i) {
        if (pending->params[i] == nullptr) {
            pending->params[i] = concrete->params[i];
        }
        else if (pending->params[i] != concrete->params[i]) {
            error(site, "sema.typeMismatch", "this block is used as '" + typeName(concrete) + "' elsewhere it takes '" +
                                                 typeName(pending->params[i]) + "'");
            return false;
        }
    }
    if (pending->result == nullptr) {
        pending->result = concrete->result;
    }
    else if (pending->result != concrete->result) {
        error(site, "sema.typeMismatch", "this block's result is used inconsistently");
        return false;
    }
    return true;
}

const Type* Analyzer::checkBlockInvoke(const Node* send, const Type* blockType, const std::vector<Node*>& arguments, const Type* expected)
{
    Type* pending = blockType->pending ? const_cast<Type*>(blockType) : nullptr;
    size_t arity = arguments.size();
    if (pending != nullptr && !pending->arityKnown) {
        pending->params.assign(arity, nullptr);
        pending->arityKnown = true;
    }
    if (blockType->params.size() != arity) {
        error(send, "sema.blockArity",
              "this block takes " + std::to_string(blockType->params.size()) + " argument(s), not " + std::to_string(arity));
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        return types_.error();
    }
    for (size_t i = 0; i < arity; ++i) {
        const Type* parameter = blockType->params[i];
        if (parameter == nullptr) {
            const Type* argumentType = check(arguments[i], nullptr);
            if (isValueType(argumentType)) {
                pending->params[i] = argumentType;
            }
            continue;
        }
        checkArgument(arguments[i], parameter);
    }

    const Type* result = blockType->result;
    if (pending != nullptr && result == nullptr && expected != nullptr && isValueType(expected)) {
        pending->result = expected;
        result = expected;
    }
    if (result == nullptr) {
        result = types_.voidType();
    }
    addSend(send, SendKind::blockInvoke, "run", blockType, result);
    model_.sends[send->id].arguments = arguments;
    return result;
}

namespace {

// `[a, b]` or `[x: a, y: b]` written as the argument of `run:`.
const std::vector<Node*>* listedArguments(const Node* argument)
{
    if (auto list = nodeCast<ArrayLiteral>(argument)) {
        return &list->elements;
    }
    if (auto tuple = nodeCast<TupleLiteral>(argument)) {
        return &tuple->elements;
    }
    return nullptr;
}

}

// `run: x` gives a one-parameter block x whole; for several parameters the argument is
// a list shaped like the parameter list, and each element is passed on its own.
bool Analyzer::runArguments(const KeywordSend* send, const Type* runnable, std::vector<Node*>& arguments)
{
    Node* argument = send->arguments[0];
    const std::vector<Node*>* listed = listedArguments(argument);
    Type* pending = runnable->pending ? const_cast<Type*>(runnable) : nullptr;
    size_t arity = runnable->params.size();
    if (pending != nullptr && !pending->arityKnown) {
        // An inferred block takes its arity from the send: a list of several is several.
        arity = listed != nullptr && listed->size() >= 2 ? listed->size() : 1;
        pending->params.assign(arity, nullptr);
        pending->arityKnown = true;
    }
    const char* what = isCFunction(runnable) ? "C function" : "block";
    if (arity == 0) {
        check(argument, nullptr);
        error(send->partRanges[0], "sema.blockArity", std::string("this ") + what + " takes no arguments; send it 'run'");
        return false;
    }
    if (arity == 1) {
        arguments = {argument};
        return true;
    }
    if (listed == nullptr || listed->size() != arity) {
        check(argument, nullptr);
        std::string count = std::to_string(arity);
        error(argument, "sema.blockArity",
              std::string("this ") + what + " takes " + count + " arguments, so 'run:' needs a list of " + count + ", such as 'run: [a, b]'" +
                  (listed == nullptr ? "" : ", not " + std::to_string(listed->size())));
        return false;
    }
    // A labelled list must match a labelled block's labels in order (D1); an unlabelled
    // list, or any list for an unlabelled block, is positional.
    auto tuple = nodeCast<TupleLiteral>(argument);
    if (tuple != nullptr && !runnable->labels.empty() && tuple->labels != runnable->labels) {
        check(argument, nullptr);
        error(argument, "sema.typeMismatch",
              "this block's parameters are labelled '" + labelSelector(runnable->labels) + "', so the list's labels must be those, in order");
        return false;
    }
    arguments = *listed;
    return true;
}

// `{ … } context: [count: 0]` (D18): each entry becomes a hidden local of the enclosing
// function, set where the block is made; inside the block the entry's name means that
// local, so the block captures it like any variable (a snapshot, or state kept between runs).
const Type* Analyzer::checkBlockContext(const KeywordSend* send, const Type* expected)
{
    auto literal = static_cast<const BlockLiteral*>(send->receiver);
    auto entries = nodeCast<TupleLiteral>(send->arguments[0]);
    if (entries == nullptr || context_.locals == nullptr) {
        check(send->arguments[0], nullptr);
        error(send->arguments[0], "sema.blockContext",
              entries == nullptr ? "a block's context entries are named, as in '{ … } context: [count: 0]'"
                                 : "a block's context entries need a message or block to live in");
        return check(literal, expected);
    }
    BlockContextInfo info;
    info.send = send;
    bool failed = false;
    for (size_t i = 0; i < entries->elements.size(); ++i) {
        const std::string& name = entries->labels[i];
        SourceRange at = entries->labelRanges[i];
        const Type* type = check(entries->elements[i], nullptr);
        for (size_t j = 0; j < i; ++j) {
            if (entries->labels[j] == name) {
                error(at, "sema.blockContext", "the context already has an entry '" + name + "'");
                failed = true;
            }
        }
        for (const Node* param : literal->params) {
            if (static_cast<const BlockParam*>(param)->name == name) {
                error(at, "sema.blockContext", "'" + name + "' is a parameter of the block, so it can't also be a context entry");
                failed = true;
            }
        }
        if (isTypeName(name)) {
            error(at, "sema.redeclared", "'" + name + "' is a type name and can't be used for a variable");
            failed = true;
        }
        if (type == types_.error()) {
            failed = true;
            continue;
        }
        if (type->kind == TypeKind::nilType) {
            error(entries->elements[i], "sema.blockContext", "'nil' alone has no type; give the entry a typed value");
            failed = true;
            continue;
        }
        if (!isValueType(type) || type->kind == TypeKind::voidType || type->pending) {
            error(entries->elements[i], "sema.blockContext", "a context entry holds a value, and '" + typeName(type) + "' isn't one");
            failed = true;
            continue;
        }
        info.names.push_back(name);
        info.locals.push_back(declareLocal(" context" + std::to_string(send->id) + "." + name, type, send, at));
        info.locals.back()->nameRange = at;
        info.initializers.push_back(entries->elements[i]);
    }
    pushScope();
    for (size_t i = 0; i < info.names.size(); ++i) {
        scopes_.back()[info.names[i]] = info.locals[i];
    }
    const Type* type = check(literal, expected);
    popScope();
    if (failed || type == types_.error()) {
        return type;
    }
    addSend(send, SendKind::blockContext, "context:", type, type);
    model_.blockContexts[send->id] = std::move(info);
    return type;
}

// `value`, `value:`, `value:value:` (before D18): a migration error, fixed to `run` / `run:`.
void Analyzer::reportOldValue(const Node* send, const Type* runnable)
{
    if (importing() || !oldValueReported_.insert(send).second) {
        return;
    }
    std::vector<FixIt> fixes;
    if (auto unary = nodeCast<UnarySend>(send)) {
        fixes.push_back(FixIt{unary->selectorRange, "run"});
    }
    else if (auto keyword = nodeCast<KeywordSend>(send)) {
        if (keyword->partRanges.size() == 1) {
            fixes.push_back(FixIt{keyword->partRanges[0], "run:"});
        }
        else {
            // The spaces around each `value:` go with it. Without the source text, a
            // parenthesised argument's range (which stops inside its parentheses) limits
            // what can be removed.
            std::string_view text = sourceText();
            auto spaceAfter = [&](uint32_t at, const Node* next) {
                if (text.empty()) {
                    return next->parenthesized ? at : next->range.begin;
                }
                while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) {
                    ++at;
                }
                return at;
            };
            auto spaceBefore = [&](uint32_t at, const Node* previous) {
                if (text.empty()) {
                    return previous->parenthesized ? at : previous->range.end;
                }
                while (at > 0 && (text[at - 1] == ' ' || text[at - 1] == '\t')) {
                    --at;
                }
                return at;
            };
            const auto& parts = keyword->partRanges;
            fixes.push_back(FixIt{{parts[0].begin, spaceAfter(parts[0].end, keyword->arguments[0])}, "run: ["});
            for (size_t i = 1; i < parts.size(); ++i) {
                uint32_t from = spaceBefore(parts[i].begin, keyword->arguments[i - 1]);
                uint32_t to = text.empty() ? parts[i].end : spaceAfter(parts[i].end, keyword->arguments[i]);
                fixes.push_back(FixIt{{from, to}, text.empty() ? "," : ", "});
            }
            fixes.push_back(FixIt{{keyword->range.end, keyword->range.end}, "]"});
        }
    }
    bool cFunction = isCFunction(canonical(runnable)) || (isOptional(runnable) && isCFunction(canonical(canonical(runnable)->inner)));
    diagnostics_.error(send->range, "sema.blockValue",
                       std::string("a ") + (cFunction ? "C function" : "block") +
                           " runs with 'run' (no arguments), 'run: x' (one) or 'run: [x, y]' (several), not 'value'",
                       fixes);
}

const Type* Analyzer::checkInlinedBranch(const Node* argument, const char* selector, const Type* expected, bool asFunction)
{
    auto literal = nodeCast<BlockLiteral>(argument);
    if (literal == nullptr || !literal->params.empty()) {
        check(argument, nullptr);
        error(argument, "sema.inlinedNeedsBlock", std::string("'") + selector + "' needs a block literal without parameters, such as '{ x := 1; }'");
        return types_.error();
    }
    newBlockInfo(literal, true);
    pushScope(&literal->statements);
    const Type* value = nullptr;
    if (asFunction) {
        bool wantsValue = expected != nullptr && expected != types_.voidType();
        value = checkInlinedBlock(literal, nullptr, wantsValue, expected, {literal, nullptr, InlinedKind::other, false, false, nullptr});
    }
    else {
        value = checkBlockValue(literal->statements, expected, false);
    }
    popScope();
    remember(literal, value);
    return value;
}

const Type* Analyzer::checkInlinedIf(const KeywordSend* send, const Type* expected)
{
    bool statementForm = statementExpression_ == send;
    bool blockValue = blockValueExpression_ == send;
    std::vector<const Type*> values;
    for (const Node* argument : send->arguments) {
        values.push_back(checkInlinedBranch(argument, send->selector.c_str(), expected, false));
    }
    const Type* result = types_.voidType();
    if (values.size() == 2 && isValueType(values[0]) && isValueType(values[1])) {
        const Type* common = commonType(values[0], values[1]);
        if (common != nullptr) {
            result = common;
            noteExecutorLoss(send, values[0], common);
            noteExecutorLoss(send, values[1], common);
        }
    }
    addSend(send, SendKind::inlineIf, send->selector, types_.boolType(), result);
    reportOldIfTrue(send, statementForm || result == types_.voidType(), blockValue && result != types_.voidType());
    return result;
}

// `c ifTrue: { … }` and its family (before D17): a migration error, fixed to an `if`
// statement, or to an `if` expression where the send's value is used.
void Analyzer::reportOldIfTrue(const KeywordSend* send, bool statementForm, bool blockValue)
{
    if (importing() || !oldValueReported_.insert(send).second) {
        return;
    }
    std::string_view text = sourceText();
    bool negated = send->selector.rfind("ifFalse:", 0) == 0;
    std::string message = std::string("'") + send->selector + "' is gone; write " +
                          (statementForm ? "an 'if' statement: 'if c { … }'" : "an 'if' expression: 'if c { a } else { b }'") +
                          (negated ? ", with 'c isFalse' for 'ifFalse:'" : "");
    auto blank = [&](uint32_t from, uint32_t to) {
        for (uint32_t i = from; i < to; ++i) {
            if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') {
                return false;
            }
        }
        return true;
    };
    std::vector<FixIt> fixes;
    std::vector<std::pair<uint32_t, uint32_t>> arms;
    // A block's value stands where `if` would start the statement, so it gets parentheses.
    bool wrap = blockValue && !send->parenthesized;
    if (blockValue) {
        statementForm = false;
    }
    bool fixable = !text.empty() && (statementForm || send->arguments.size() == 2);
    for (const Node* argument : send->arguments) {
        auto literal = nodeCast<BlockLiteral>(argument);
        if (literal == nullptr || !literal->params.empty() || literal->range.end == 0) {
            fixable = false;
            continue;
        }
        if (statementForm) {
            continue;
        }
        // An expression arm holds one value: `{ a }`, the `;` after it dropped.
        auto only = literal->statements.size() == 1 ? nodeCast<ExpressionStmt>(literal->statements[0]) : nullptr;
        bool failing = literal->statements.size() == 1 && literal->statements[0]->kind == NodeKind::failStmt;
        if (only == nullptr && !failing) {
            fixable = false;
            continue;
        }
        if (only != nullptr && !text.empty()) {
            uint32_t end = only->expression->range.end;
            if (only->expression->parenthesized) {
                while (end < text.size() && text[end] != ')') {
                    ++end;
                }
                ++end;
            }
            uint32_t close = literal->range.end - 1;
            uint32_t semicolon = end;
            while (semicolon < close && text[semicolon] != ';') {
                ++semicolon;
            }
            if (semicolon < close) {
                if (!blank(end, semicolon) || !blank(semicolon + 1, close)) {
                    fixable = false;
                    continue;
                }
                arms.push_back({semicolon, semicolon + 1});
            }
        }
    }
    if (!fixable) {
        bool armWithStatements = !text.empty() && !statementForm && send->arguments.size() == 2;
        diagnostics_.error(send->range, "sema.oldIfTrue", message + (armWithStatements ? "; an arm with statements needs the 'if' statement" : ""));
        return;
    }
    const Node* receiver = send->receiver;
    uint32_t open = receiver->range.begin;
    uint32_t close = receiver->range.end;
    if (receiver->parenthesized) {
        while (open > 0 && text[open - 1] != '(') {
            --open;
        }
        --open;
        while (close < text.size() && text[close] != ')') {
            ++close;
        }
        ++close;
    }
    bool hasBlock = text.substr(receiver->range.begin, receiver->range.end - receiver->range.begin).find('{') != std::string_view::npos;
    bool compound = receiver->kind == NodeKind::binarySend || receiver->kind == NodeKind::keywordSend;
    bool addParentheses = !receiver->parenthesized && (hasBlock || (negated && compound));
    if (receiver->parenthesized && !hasBlock && !negated) {
        fixes.push_back(FixIt{{open, receiver->range.begin}, "if "});
        fixes.push_back(FixIt{{receiver->range.end, close}, ""});
    }
    else if (addParentheses) {
        fixes.push_back(FixIt{{open, open}, "if ("});
    }
    else {
        fixes.push_back(FixIt{{open, open}, "if "});
    }
    fixes.push_back(FixIt{{close, send->arguments[0]->range.begin}, std::string(addParentheses ? ")" : "") + (negated ? " isFalse " : " ")});
    if (send->arguments.size() == 2) {
        fixes.push_back(FixIt{{send->arguments[0]->range.end, send->arguments[1]->range.begin}, " else "});
    }
    for (const auto& [from, to] : arms) {
        fixes.push_back(FixIt{{from, to}, ""});
    }
    if (wrap) {
        fixes.front().replacement = "(" + fixes.front().replacement;
        fixes.push_back(FixIt{{send->range.end, send->range.end}, ")"});
    }
    std::sort(fixes.begin(), fixes.end(), [](const FixIt& a, const FixIt& b) { return a.range.begin < b.range.begin; });
    diagnostics_.error(send->range, "sema.oldIfTrue", message, fixes);
}

// `x ifNil: default` (E3): the unwrapped value, or the default when `x` is nil. An
// optional default (or nil) keeps the answer optional.
const Type* Analyzer::checkOptionalOr(const KeywordSend* send, const Type* receiver)
{
    const Node* fallback = send->arguments[0];
    const Type* type = check(fallback, receiver->inner);
    if (type == types_.error()) {
        return types_.error();
    }
    const Type* result = type->kind == TypeKind::nilType || isOptional(type) ? receiver : receiver->inner;
    if (!requireAssignable(fallback, type, result, "use")) {
        return types_.error();
    }
    addSend(send, SendKind::optionalOr, send->selector, receiver, result);
    return result;
}

// D4 option B: a `return` in a block of a statement-level `ifNil:`/`ifNotNil:` would only
// end the block, which reads as leaving the message; the fix-it writes an `if` statement.
void Analyzer::reportReturnInNilBlock(const ReturnStmt* statement, const InlinedBlock& block)
{
    if (importing() || !oldValueReported_.insert(statement).second) {
        return;
    }
    std::string message = "'return' here would only end this block, not the message; write the send as an 'if' statement: "
                          "'if x <> nil { … }'";
    if (block.send != nullptr && leavesFixed_.insert(block.send).second) {
        pendingLeaves_.push_back({statement, block.send, message});
        return;
    }
    diagnostics_.error(statement->range, "sema.returnInNilBlock", message);
}

// `break` or `continue` can't leave a block (D4); a statement-level loop send gets a `for` fix-it.
void Analyzer::reportJumpLeavesBlock(const Node* statement)
{
    if (importing() || !oldValueReported_.insert(statement).second) {
        return;
    }
    const char* what = statement->kind == NodeKind::breakStmt ? "break" : "continue";
    const InlinedBlock* block = innermostInlined();
    std::vector<FixIt> fixes;
    std::string rewrite = "set a variable and act on it after the send";
    if (block != nullptr && block->kind == InlinedKind::loop) {
        rewrite = "write the loop as a 'for' statement: 'for x in xs { … }' ('return;' ends one run of the block, like 'continue')";
        // In a `for` body `return` would leave the message, so a block that has one isn't rewritten.
        std::function<bool(const Node*)> returns = [&](const Node* node) {
            if (node->kind == NodeKind::returnStmt) {
                return true;
            }
            for (const ChildRef& child : childrenOf(node)) {
                if (child.node->kind != NodeKind::blockLiteral && returns(child.node)) {
                    return true;
                }
            }
            return false;
        };
        bool hasReturn = false;
        for (const Node* inner : block->literal->statements) {
            hasReturn = hasReturn || returns(inner);
        }
        if (block->forFix && block->statement && !hasReturn && leavesFixed_.insert(block->send).second) {
            fixes = loopStatementFix(block->send);
        }
    }
    diagnostics_.error(statement->range, "sema.jumpLeavesBlock",
                       std::string("'") + what + "' can't leave a block, which runs as its own function; " + rewrite, fixes);
}

void Analyzer::flushPendingLeaves(const KeywordSend* send)
{
    for (auto it = pendingLeaves_.begin(); it != pendingLeaves_.end();) {
        if (it->send != send) {
            ++it;
            continue;
        }
        diagnostics_.error(it->statement->range, "sema.returnInNilBlock", it->message, ifNilStatementFix(send));
        it = pendingLeaves_.erase(it);
    }
}

// `x ifNil: { … }`, `x ifNotNil: { [v] … }` and the two-block forms, as a statement:
// `if x = nil { … } else { … }`. An `ifNotNil:` block's parameter becomes `x`, which
// narrows, so `x` must be a local that can.
std::vector<FixIt> Analyzer::ifNilStatementFix(const KeywordSend* send)
{
    std::string_view text = sourceText();
    if (text.empty()) {
        return {};
    }
    std::vector<std::string> parts = selectorParts(send->selector);
    std::vector<const BlockLiteral*> literals;
    for (const Node* argument : send->arguments) {
        auto literal = nodeCast<BlockLiteral>(argument);
        if (literal == nullptr || literal->range.end == 0) {
            return {};
        }
        literals.push_back(literal);
    }
    const Node* receiver = send->receiver;
    SourceRange whole = withParentheses(text, receiver);
    std::string receiverText(text.substr(whole.begin, whole.end - whole.begin));
    bool compound = receiver->kind == NodeKind::binarySend || receiver->kind == NodeKind::keywordSend;
    if (!receiver->parenthesized && (compound || receiverText.find('{') != std::string::npos)) {
        receiverText = "(" + receiverText + ")";
    }
    std::vector<FixIt> fixes;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (parts[i] != "ifNotNil:") {
            continue;
        }
        auto name = nodeCast<Identifier>(receiver);
        const BlockInfo* info = model_.blockOf(literals[i]);
        const LocalInfo* local = name != nullptr ? model_.localOf(receiver) : nullptr;
        if (local == nullptr || info == nullptr || info->params.empty() || !narrowable(local)) {
            return {};
        }
        const LocalInfo* bound = info->params[0];
        ParamList params = paramList(text, literals[i]);
        if (!params.found) {
            return {};
        }
        fixes.push_back(FixIt{params.range, ""});
        if (bound->name == name->name) {
            continue;
        }
        // Each use of the parameter becomes the receiver; in a block function only a parameter stays narrowed.
        bool ok = true;
        std::function<void(const Node*, bool)> rename = [&](const Node* node, bool inFunction) {
            if (node == nullptr || !ok) {
                return;
            }
            if (auto literal = nodeCast<BlockLiteral>(node)) {
                const BlockInfo* nested = model_.blockOf(literal);
                inFunction = inFunction || (nested != nullptr && !nested->inlined);
            }
            if (node->kind == NodeKind::identifier && model_.localOf(node) == bound) {
                if (inFunction && !local->isParameter) {
                    ok = false;
                    return;
                }
                fixes.push_back(FixIt{node->range, name->name});
            }
            for (const ChildRef& child : childrenOf(node)) {
                rename(child.node, inFunction);
            }
        };
        for (const Node* statement : literals[i]->statements) {
            rename(statement, false);
        }
        if (!ok) {
            return {};
        }
    }
    fixes.push_back(FixIt{{whole.begin, literals[0]->range.begin}, "if " + receiverText + (parts[0] == "ifNil:" ? " = nil " : " <> nil ")});
    if (literals.size() == 2) {
        fixes.push_back(FixIt{{literals[0]->range.end, literals[1]->range.begin}, " else "});
    }
    std::sort(fixes.begin(), fixes.end(), [](const FixIt& a, const FixIt& b) { return a.range.begin < b.range.begin; });
    return fixes;
}

// `a to: b do: { [i] … }` → `for i in a to: b { … }`, `xs do: { [x] … }` → `for x in xs { … }`,
// `n timesRepeat: { … }` → `for _ in 1 to: n { … }`.
std::vector<FixIt> Analyzer::loopStatementFix(const KeywordSend* send)
{
    std::string_view text = sourceText();
    auto literal = nodeCast<BlockLiteral>(send->arguments.back());
    if (text.empty() || literal == nullptr || literal->range.end == 0 || text[literal->range.begin] != '{') {
        return {};
    }
    SourceRange receiver = withParentheses(text, send->receiver);
    std::string head;
    std::string variable = "_";
    uint32_t end = literal->range.begin + 1;
    if (send->selector == "timesRepeat:") {
        head = "1 to: " + std::string(text.substr(receiver.begin, receiver.end - receiver.begin));
    }
    else {
        ParamList params = paramList(text, literal);
        if (!params.found) {
            return {};
        }
        variable = params.inside;
        end = params.range.end;
        uint32_t headEnd = send->selector == "to:do:" ? withParentheses(text, send->arguments[0]).end : receiver.end;
        head = std::string(text.substr(receiver.begin, headEnd - receiver.begin));
    }
    if (head.find('{') != std::string::npos) {
        return {};
    }
    return {FixIt{{receiver.begin, end}, "for " + variable + " in " + head + " {"}};
}

// `return …;` around a block's last expression.
std::vector<FixIt> Analyzer::blockReturnFix(const BlockLiteral* block, const ExpressionStmt* last)
{
    std::string_view text = sourceText();
    std::vector<FixIt> fixes;
    if (!text.empty() && block->range.end != 0) {
        SourceRange value = withParentheses(text, last->expression);
        fixes.push_back(FixIt{{value.begin, value.begin}, "return "});
        uint32_t close = block->range.end - 1;
        if (blankText(text, value.end, close)) {
            fixes.push_back(FixIt{{value.end, value.end}, ";"});
        }
    }
    return fixes;
}

const Type* Analyzer::checkInlinedToDo(const KeywordSend* send)
{
    bool statement = statementExpression_ == send;
    auto literal = nodeCast<BlockLiteral>(send->arguments[1]);
    if (literal == nullptr || literal->params.size() != 1) {
        check(send->arguments[0], nullptr);
        check(send->arguments[1], nullptr);
        error(send->arguments[1], "sema.inlinedNeedsBlock", "'to:do:' needs a block literal with one parameter, such as '{ [i] ... }'");
        return types_.error();
    }
    auto param = static_cast<const BlockParam*>(literal->params[0]);
    const Type* declared = param->type != nullptr ? resolveType(param->type) : nullptr;
    const Type* common = checkOperandPair(send->receiver, send->arguments[0], declared, "the bounds of 'to:do:'", send);
    const Type* elementType = common;
    if (common != types_.error() && !isInteger(common)) {
        error(send, "sema.invalidInterval", "the bounds of 'to:do:' must be integers");
        elementType = types_.error();
    }
    if (declared != nullptr && elementType != types_.error() && requireAssignable(send, elementType, declared, "iterate")) {
        elementType = declared;
    }
    BlockInfo* info = newBlockInfo(literal, true);
    pushScope(&literal->statements);
    LocalInfo* local = declareLocal(param->name, elementType, param, param->range);
    local->readOnly = true;
    info->params.push_back(local);
    model_.localRefs[param->id] = local;
    checkInlinedBlock(literal, types_.voidType(), false, nullptr, {literal, send, InlinedKind::loop, statement, true, nullptr});
    popScope();
    remember(literal, types_.voidType());
    addSend(send, SendKind::inlineToDo, "to:do:", elementType, types_.voidType());
    return types_.voidType();
}

const Type* Analyzer::checkInlinedTimesRepeat(const KeywordSend* send, const Type* receiver)
{
    bool statement = statementExpression_ == send;
    auto literal = nodeCast<BlockLiteral>(send->arguments[0]);
    if (literal == nullptr || !literal->params.empty()) {
        check(send->arguments[0], nullptr);
        error(send->arguments[0], "sema.inlinedNeedsBlock", "'timesRepeat:' needs a block literal without parameters");
        return types_.error();
    }
    newBlockInfo(literal, true);
    pushScope(&literal->statements);
    checkInlinedBlock(literal, types_.voidType(), false, nullptr, {literal, send, InlinedKind::loop, statement, true, nullptr});
    popScope();
    remember(literal, types_.voidType());
    addSend(send, SendKind::inlineTimesRepeat, "timesRepeat:", receiver, types_.voidType());
    return types_.voidType();
}

// ---------------------------------------------------------------------------
// scopes and flow

void Analyzer::pushScope(const void* owner)
{
    const void* outer = scopeOwners_.empty() ? nullptr : scopeOwners_.back();
    if (owner != nullptr && owner != outer) {
        model_.scopeParents.emplace(owner, outer);
    }
    scopes_.emplace_back();
    scopeOwners_.push_back(owner != nullptr ? owner : outer);
}

void Analyzer::keyScope(const void* owner)
{
    model_.scopeParents.emplace(owner, scopeOwners_.back());
    scopeOwners_.back() = owner;
}

LocalInfo* Analyzer::declareLocal(const std::string& name, const Type* type, const Node* decl, SourceRange nameRange)
{
    if (scopes_.back().count(name) != 0) {
        error(nameRange, "sema.redeclared", "'" + name + "' is already declared in this scope");
    }
    if (isTypeName(name) || (!model_.program.name.empty() && name == model_.program.name)) {
        error(nameRange, "sema.redeclared", "'" + name + "' is a type name and can't be used for a variable");
    }
    auto local = std::make_unique<LocalInfo>();
    local->name = name;
    local->type = type;
    local->decl = decl;
    if (!name.empty() && name.front() != ' ') {   // a hidden local's starts with a space
        local->nameRange = {nameRange.begin, nameRange.begin + static_cast<uint32_t>(name.size())};
    }
    local->owner = context_.block;
    local->scope = scopeOwners_.empty() ? nullptr : scopeOwners_.back();
    local->index = static_cast<uint32_t>(context_.locals->size());
    LocalInfo* raw = local.get();
    context_.locals->push_back(raw);
    scopes_.back()[name] = raw;
    model_.locals.push_back(std::move(local));
    return raw;
}

// Looking up a variable owned by an enclosing function records it as captured
// by every block function between here and its owner.
LocalInfo* Analyzer::lookupLocal(const std::string& name)
{
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        auto found = it->find(name);
        if (found == it->end()) {
            continue;
        }
        LocalInfo* local = found->second;
        for (BlockInfo* block = context_.block; block != nullptr && block != local->owner;
             block = const_cast<BlockInfo*>(block->parent)) {
            if (std::find(block->captures.begin(), block->captures.end(), local) == block->captures.end()) {
                block->captures.push_back(local);
            }
            local->captured = true;
        }
        return local;
    }
    return nullptr;
}

const Node* Analyzer::rootNode(const Node* node) const
{
    if (namesThreadLocal(node)) {
        return node;
    }
    if (auto access = nodeCast<FieldAccess>(node); access != nullptr && !isClass(model_.typeOf(access->receiver))) {
        return rootNode(access->receiver);
    }
    if (auto keyword = nodeCast<KeywordSend>(node); keyword != nullptr && keyword->selector == "at:") {
        const Type* type = model_.typeOf(keyword->receiver);
        if (type != nullptr && canonical(type)->kind == TypeKind::fixedArray) {
            return rootNode(keyword->receiver);
        }
    }
    return node;
}

const LocalInfo* Analyzer::rootLocal(const Node* node) const
{
    const Node* root = rootNode(node);
    if (const LocalInfo* self = valueSelf(root)) {
        return self;
    }
    auto identifier = nodeCast<Identifier>(root);
    return identifier != nullptr ? model_.localOf(identifier) : nullptr;
}

bool Analyzer::rootsAtObjectField(const Node* node) const
{
    const Node* root = rootNode(node);
    if (root->kind == NodeKind::fieldAccess) {
        return true;   // of an object: rootNode goes through a record's
    }
    auto identifier = nodeCast<Identifier>(root);
    if (identifier == nullptr) {
        return false;
    }
    auto field = model_.selfFieldRefs.find(identifier->id);
    return field != model_.selfFieldRefs.end() && field->second->owner != nullptr;
}

bool Analyzer::isTypeName(const std::string& name) const
{
    if (types_.builtin(name) != nullptr) {
        return true;
    }
    // Looking a name up only reports when given a range, so this changes nothing.
    Declaration declared = const_cast<Analyzer*>(this)->lookupName(name);
    return declared.isType();
}

bool Analyzer::alwaysReturns(const std::vector<Node*>& statements, bool orLeavesLoop) const
{
    for (const Node* statement : statements) {
        if (alwaysReturns(statement, orLeavesLoop)) {
            return true;
        }
    }
    return false;
}

bool Analyzer::alwaysReturns(const Node* statement, bool orLeavesLoop) const
{
    switch (statement->kind) {
    case NodeKind::returnStmt:
    case NodeKind::failStmt:
        return true;
    case NodeKind::breakStmt:
    case NodeKind::continueStmt:
        return orLeavesLoop;
    case NodeKind::statementGroup:
        return alwaysReturns(static_cast<const StatementGroup*>(statement)->statements, orLeavesLoop);
    case NodeKind::ifStmt: {
        auto ifStmt = static_cast<const IfStmt*>(statement);
        return ifStmt->elseBody != nullptr && alwaysReturns(ifStmt->thenBody, orLeavesLoop) && alwaysReturns(ifStmt->elseBody, orLeavesLoop);
    }
    case NodeKind::loopStmt:
        return !breaksOut(static_cast<const LoopStmt*>(statement)->body, 0);
    case NodeKind::caseStmt: {
        auto caseStmt = static_cast<const CaseStmt*>(statement);
        bool exhaustive = model_.exhaustiveCases.count(caseStmt->id) != 0;
        if (caseStmt->elseBody == nullptr ? !exhaustive : !alwaysReturns(caseStmt->elseBody, orLeavesLoop)) {
            return false;
        }
        for (const Node* node : caseStmt->entries) {
            auto entry = nodeCast<CaseEntry>(node);
            auto body = entry != nullptr ? nodeCast<BlockLiteral>(entry->body) : nullptr;
            if (body == nullptr || !alwaysReturns(body->statements, orLeavesLoop)) {
                return false;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

bool Analyzer::breaksOut(const Node* node, int depth) const
{
    if (node->kind == NodeKind::breakStmt) {
        return depth == 0;
    }
    int inner = depth;
    if (node->kind == NodeKind::whileStmt || node->kind == NodeKind::forStmt || node->kind == NodeKind::loopStmt) {
        inner = depth + 1;
    }
    if (const SendInfo* send = model_.sendOf(node)) {
        if (send->kind == SendKind::inlineToDo || send->kind == SendKind::inlineTimesRepeat || send->kind == SendKind::inlineEnumDo ||
            send->kind == SendKind::inlineDo) {
            inner = depth + 1;
        }
    }
    for (const ChildRef& child : childrenOf(node)) {
        if (breaksOut(child.node, inner)) {
            return true;
        }
    }
    return false;
}

}

namespace bob::sema {

void analyze(const ast::Unit* unit, SemanticModel& model, DiagnosticEngine& diagnostics)
{
    analyze(unit, model, diagnostics, AnalyzeOptions{});
}

void analyze(const ast::Unit* unit, SemanticModel& model, DiagnosticEngine& diagnostics, const AnalyzeOptions& options)
{
    detail::Analyzer analyzer(model, diagnostics, options);
    analyzer.run(unit);
    if (options.forTools) {
        analyzer.describeForTools();
    }
    reportCopiesAtUses(model, diagnostics);
}

}
