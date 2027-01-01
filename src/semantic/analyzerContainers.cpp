// Strings, built-in containers and element-type inference (phase 5).

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

const char* viewName(const Type* view)
{
    static const char* names[] = {"bytes", "codepoints", "graphemes"};
    return names[view->count];
}

}

// ---------------------------------------------------------------------------
// element-type inference

const Type* Analyzer::elementOf(const Type* container, const Node* site, bool required)
{
    const Type* type = canonical(container);
    if (type->pending) {
        if (required) {
            error(site, "sema.cannotInferElement",
                  "the element type of this '" + type->name + "' isn't known yet; add an element first or declare it as '" +
                      (type->kind == TypeKind::hashtable ? std::string("hashtable keys: K values: V") : type->name + " of: T") + "'");
        }
        return nullptr;
    }
    return type->inner;
}

bool Analyzer::settleContainer(const Type* pendingType, const Type* key, const Type* element, const Node* site)
{
    const Type* current = canonical(pendingType);
    if (element == types_.error() || key == types_.error()) {
        return false;
    }
    if (!current->pending) {
        return true;
    }
    auto valid = [&](const Type* type, const char* role) {
        type = canonical(type);
        if (!isValueType(type) || type->pending) {
            bool block = isBlock(type);
            error(site, block ? "sema.cannotInferBlock" : "sema.invalidElementType",
                  block          ? std::string("a block stored in a container needs its parameter types; write them, as in '{ [x: int32] … }'")
                  : type->pending ? std::string("a nested container needs its element type written out, such as 'array of: int32'")
                                  : "'" + typeName(type) + "' can't be " + role);
            return false;
        }
        return fitsHeapAlignment(site, type, "a container's buffer");
    };
    const Type* concrete = nullptr;
    switch (current->kind) {
    case TypeKind::array:
        if (!valid(element, "an array element")) {
            return false;
        }
        concrete = types_.arrayOf(canonical(element));
        break;
    case TypeKind::dictionary:
        if (!valid(element, "a dictionary value")) {
            return false;
        }
        concrete = types_.dictionaryOf(canonical(element));
        break;
    case TypeKind::hashtable:
        if (!valid(element, "a value") || !valid(key, "a key")) {
            return false;
        }
        if (!canBeKey(key)) {
            error(site, "sema.invalidKeyType", whyNotKey(key));
            return false;
        }
        concrete = types_.hashtableOf(canonical(key), canonical(element));
        break;
    case TypeKind::set:
        if (!valid(element, "a set element")) {
            return false;
        }
        if (!canBeKey(element)) {
            error(site, "sema.invalidKeyType", whyNotKey(element));
            return false;
        }
        if (!fitsEnumSet(site, element)) {
            const_cast<Type*>(current)->resolved = types_.error();
            return false;
        }
        concrete = types_.setOf(canonical(element));
        break;
    default:
        return false;
    }
    const_cast<Type*>(current)->resolved = concrete;
    return true;
}

bool Analyzer::unifyContainer(const Type* pendingType, const Type* concreteType, const Node* site)
{
    const Type* pending = canonical(pendingType);
    const Type* concrete = canonical(concreteType);
    if (pending == concrete) {
        return true;
    }
    if (concrete->pending) {
        const_cast<Type*>(pending)->resolved = concrete;
        return true;
    }
    if (!settleContainer(pending, concrete->key, concrete->inner, site)) {
        return false;
    }
    if (canonical(pending) != concrete) {
        error(site, "sema.typeMismatch", "this is a '" + typeName(concrete) + "', but '" + typeName(pending) + "' is expected");
        return false;
    }
    return true;
}

void Analyzer::finalizePendingContainers()
{
    settleEnumSetSends();
    auto report = [&](const Type* type, const Node* where, const char* what, const std::string& name) {
        if (type == nullptr || where == nullptr) {
            return;
        }
        const Type* c = canonical(type);
        if (c->pending && c->kind != TypeKind::block) {
            error(where, "sema.cannotInferElement",
                  std::string("the element type of ") + what + "'" + name + "' can't be inferred; nothing is ever stored into it, so declare it as '" +
                      (c->kind == TypeKind::hashtable ? std::string("hashtable keys: K values: V") : c->name + " of: T") + "'");
        }
    };
    for (const auto& local : model_.locals) {
        report(local->type, local->decl, "", local->name);
    }
    for (const auto& info : model_.classes) {
        for (const FieldInfo& field : info->fields) {
            if (field.owner == info.get() && isChecked(info->origin)) {
                report(field.type, field.decl, "field ", field.name);
            }
        }
    }
    for (const auto& message : model_.messages) {
        if (message->decl != nullptr && message->decl->returnType != nullptr && isChecked(message->origin)) {
            report(message->returnType, message->decl->returnType, "the result of ", message->selector);
        }
    }
}

// A set is taken for a hash set until its element type is known, and an enum's is a mask.
void Analyzer::settleEnumSetSends()
{
    for (auto& [id, send] : model_.sends) {
        const Type* type = canonical(send.operandType);
        if (!isBitSet(type)) {
            continue;
        }
        switch (send.kind) {
        case SendKind::setLiteral:
            send.kind = SendKind::bitSetLiteral;
            break;
        case SendKind::containerCount:
            send.kind = SendKind::bitSetCount;
            break;
        case SendKind::containerIsEmpty:
            send.kind = SendKind::bitSetIsEmpty;
            break;
        case SendKind::containerAdd:
        case SendKind::containerRemove:
            send.kind = SendKind::bitSetMutate;
            break;
        default:
            break;
        }
    }
}

void Analyzer::requireMutable(const Node* receiver, const std::string& selector)
{
    if (!isAssignableTarget(receiver)) {
        error(receiver, "sema.notAssignable", "'" + selector + "' changes the container, so its receiver must be a variable or field");
        return;
    }
    checkChange(receiver, receiver, selector);
}

const Type* Analyzer::mergeElementTypes(const std::vector<const Type*>& elementTypes, const Node* site)
{
    std::vector<const Type*> types;
    bool sawNil = false;
    for (const Type* type : elementTypes) {
        type = canonical(type);
        if (type == types_.error()) {
            return types_.error();
        }
        if (type->kind == TypeKind::nilType) {
            sawNil = true;
            continue;
        }
        if (!isValueType(type) || type->pending) {
            error(site, "sema.invalidElementType", "'" + typeName(type) + "' can't be an element of a literal");
            return types_.error();
        }
        types.push_back(type);
    }
    if (types.empty()) {
        error(site, "sema.cannotInfer", "can't infer an element type from nil alone; declare the container");
        return types_.error();
    }
    const Type* common = types.front();
    for (size_t i = 1; i < types.size() && common != nullptr; ++i) {
        common = commonType(common, types[i]);
    }
    if (common == nullptr && std::all_of(types.begin(), types.end(), [](const Type* t) { return isClass(t); })) {
        // The closest class or protocol every element is a kind of.
        std::vector<ClassInfo*> candidates;
        for (ClassInfo* info = types.front()->classInfo; info != nullptr; info = info->superclass) {
            candidates.push_back(info);
        }
        std::vector<ClassInfo*> pending{types.front()->classInfo};
        while (!pending.empty()) {
            ClassInfo* info = pending.back();
            pending.pop_back();
            for (ClassInfo* protocol : info->protocols) {
                candidates.push_back(protocol);
                pending.push_back(protocol);
            }
            if (info->superclass != nullptr) {
                pending.push_back(info->superclass);
            }
        }
        for (ClassInfo* candidate : candidates) {
            if (std::all_of(types.begin(), types.end(), [&](const Type* t) { return t->classInfo->isKindOf(candidate); })) {
                common = candidate->type;
                break;
            }
        }
    }
    if (common == nullptr) {
        std::string names;
        for (size_t i = 0; i < types.size(); ++i) {
            if (names.find("'" + typeName(types[i]) + "'") == std::string::npos) {
                names += (names.empty() ? "" : ", ") + ("'" + typeName(types[i]) + "'");
            }
        }
        std::string tupleHint = site->kind == NodeKind::arrayLiteral
                                    ? ". For a tuple, declare its type ('t: tuple [int32, string] := …') or name its elements ('[count: 3, name: \"x\"]')"
                                    : "";
        error(site, "sema.mixedElementTypes",
              "these elements have no common type (" + names +
                  "); every element must convert to one type, or be objects sharing a class or protocol" + tupleHint);
        return types_.error();
    }
    for (const Type* type : types) {
        noteExecutorLoss(site, type, common);
    }
    if (sawNil) {
        if (isOptional(common)) {
            error(site, "sema.invalidElementType", "nil can't be mixed into '" + typeName(common) + "'");
            return types_.error();
        }
        common = types_.optionalOf(common);
    }
    return common;
}

// ---------------------------------------------------------------------------
// literals

const Type* Analyzer::checkArrayLiteral(const ArrayLiteral* literal, const Type* expected)
{
    const Type* want = canonical(expected);
    if (isTuple(want) || (isOptional(want) && isTuple(want->inner))) {
        return checkTupleLiteral(literal, literal->elements, nullptr, expected);
    }
    auto checkAll = [&](const Type* element) {
        for (const Node* node : literal->elements) {
            checkArgument(node, element);
        }
    };
    if (isBitSet(want)) {
        checkAll(want->inner);
        addSend(literal, SendKind::bitSetLiteral, "", want, want);
        return want;
    }
    if (want != nullptr && want->kind == TypeKind::fixedArray) {
        if (literal->elements.size() != want->count) {
            error(literal, "sema.wrongElementCount",
                  "a '" + want->name + "' has " + std::to_string(want->count) + " elements, but this literal has " +
                      std::to_string(literal->elements.size()));
        }
        checkAll(want->inner);
        addSend(literal, SendKind::fixedArrayLiteral, "", want, want);
        return want;
    }
    bool wantsSet = want != nullptr && want->kind == TypeKind::set;
    if (want != nullptr && (want->kind == TypeKind::array || wantsSet) && !want->pending) {
        checkAll(want->inner);
        addSend(literal, wantsSet ? SendKind::setLiteral : SendKind::arrayLiteral, "", want, want);
        return want;
    }

    // Infer the element type from the elements.
    if (literal->elements.empty()) {
        const Type* type = want != nullptr && want->pending && (want->kind == TypeKind::array || wantsSet)
                               ? want
                               : types_.pendingContainer(TypeKind::array);
        addSend(literal, wantsSet ? SendKind::setLiteral : SendKind::arrayLiteral, "", type, type);
        return type;
    }
    const Node* anchorNode = nullptr;
    bool anyReal = false;
    for (const Node* node : literal->elements) {
        if (!isUntypedLiteral(node)) {
            anchorNode = anchorNode == nullptr ? node : anchorNode;
        }
        anyReal = anyReal || node->kind == NodeKind::realLiteral;
    }
    const Type* anchor = anchorNode != nullptr ? check(anchorNode, nullptr) : anyReal ? types_.real64() : nullptr;
    std::vector<const Type*> elementTypes;
    for (const Node* node : literal->elements) {
        const Type* hint = isNumeric(decay(anchor)) ? decay(anchor) : nullptr;
        if (isUntypedLiteral(node) && node->kind == NodeKind::realLiteral && !isReal(hint)) {
            hint = nullptr;
        }
        elementTypes.push_back(node == anchorNode ? anchor : check(node, hint));
    }
    const Type* element = mergeElementTypes(elementTypes, literal);
    if (element == types_.error()) {
        return types_.error();
    }
    if (wantsSet) {
        if (!canBeKey(element)) {
            error(literal, "sema.invalidKeyType", whyNotKey(element));
            return types_.error();
        }
        if (!fitsEnumSet(literal, element)) {
            if (want->pending) {
                const_cast<Type*>(want)->resolved = types_.error();
            }
            return types_.error();
        }
        const Type* type = types_.setOf(element);
        addSend(literal, isBitSet(type) ? SendKind::bitSetLiteral : SendKind::setLiteral, "", type, type);
        return type;
    }
    const Type* type = types_.arrayOf(element);
    addSend(literal, SendKind::arrayLiteral, "", type, type);
    return type;
}

// ---------------------------------------------------------------------------
// iteration

const Type* Analyzer::checkCollectionIterable(const ForStmt* statement)
{
    const Node* iterable = statement->iterable;
    const Type* type = canonical(check(iterable, nullptr));
    if (type == types_.error()) {
        return type;
    }
    const Type* element = nullptr;
    if (isStringView(type) || type->kind == TypeKind::slice) {
        element = type->inner;
    }
    else if (type->kind == TypeKind::array || type->kind == TypeKind::fixedArray || type->kind == TypeKind::set) {
        element = elementOf(type, iterable, true);
        if (element == nullptr) {
            return types_.error();
        }
    }
    else if (isString(type)) {
        error(iterable, "sema.notIterable", "a string has no single length; iterate a view: 's bytes', 's codepoints' or 's graphemes'");
        return types_.error();
    }
    else if (type->kind == TypeKind::dictionary || type->kind == TypeKind::hashtable) {
        error(iterable, "sema.notIterable", "iterate 'd keys' or 'd values', or use 'd keysAndValuesDo: { [k, v] ... }'");
        return types_.error();
    }
    else if (type->kind == TypeKind::classType && type->classInfo != nullptr && type->classInfo->lookup("do:") != nullptr) {
        // Run through the class's `do:` (design §5.5, D19); checkFor lowers the loop.
        forDoSubject_ = type;
        return nullptr;
    }
    else {
        error(iterable, "sema.notIterable",
              "'" + typeName(type) + "' can't be iterated; use an interval 'a to: b', an enum, a subrange, a collection, or give its class a "
                                     "'do:' whose block answers 'bool'");
        return types_.error();
    }
    addSend(statement, SendKind::collectionRange, "", type, element);
    return element;
}

// ---------------------------------------------------------------------------
// strings and characters

const Type* Analyzer::checkStringUnary(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    if (selector == "printString") {
        if (isPayloadEnum(receiver) && !isPrintable(receiver)) {
            const EnumMemberInfo* member = unprintablePayload(receiver);
            error(send->selectorRange, "sema.notPrintable",
                  "'" + receiver->enumInfo->name + "' has no printString: its member '" + member->name + "' carries a '" + typeName(member->payload) +
                      "', which can't be printed");
            return types_.error();
        }
        if (!isPrintable(receiver)) {
            return nullptr;
        }
        addSend(send, SendKind::printString, selector, receiver, types_.string());
        return types_.string();
    }
    if (isString(receiver)) {
        int view = selector == "bytes" ? 0 : selector == "codepoints" ? 1 : selector == "graphemes" ? 2 : -1;
        if (view >= 0) {
            const Type* type = types_.stringView(view);
            addSend(send, SendKind::stringView, selector, receiver, type);
            return type;
        }
        if (selector == "isEmpty") {
            addSend(send, SendKind::stringIsEmpty, selector, receiver, types_.boolType());
            return types_.boolType();
        }
        if (selector == "utf16Count") {
            addSend(send, SendKind::stringUtf16Count, selector, receiver, types_.int64());
            return types_.int64();
        }
        if (selector == "toUtf8") {
            const Type* type = types_.arrayOf(types_.uint8());
            addSend(send, SendKind::stringToUtf8, selector, receiver, type);
            return type;
        }
        if (selector == "size" || selector == "length" || selector == "count") {
            error(send->selectorRange, "sema.unknownMessage",
                  "a string has no single '" + selector + "'; ask a view: 's bytes count', 's codepoints count' or 's graphemes count'");
            return types_.error();
        }
    }
    if (isStringView(receiver) && selector == "count") {
        addSend(send, SendKind::stringViewCount, viewName(receiver), receiver, types_.int64());
        return types_.int64();
    }
    return receiver->kind == TypeKind::character ? checkCoreSend(send, receiver, selector) : nullptr;
}

const Type* Analyzer::checkStringKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    (void)expected;
    const std::string& selector = send->selector;
    const Node* argument = send->arguments.empty() ? nullptr : send->arguments[0];
    if (receiver->kind == TypeKind::meta) {
        const Type* instance = receiver->instance;
        if (isString(instance) && (selector == "fromUtf8:" || selector == "fromUtf8Lossy:")) {
            checkArgument(argument, types_.arrayOf(types_.uint8()));
            bool lossy = selector == "fromUtf8Lossy:";
            const Type* result = lossy ? types_.string() : types_.optionalOf(types_.string());
            addSend(send, lossy ? SendKind::stringFromUtf8Lossy : SendKind::stringFromUtf8, selector, instance, result);
            return result;
        }
        // C's strings (design §6.9 step 2): read through a pointer up to the NUL (or `count:`
        // units), invalid UTF-8 and unpaired surrogates becoming U+FFFD.
        bool utf16 = selector == "fromUtf16:" || selector == "fromUtf16:count:";
        if (isString(instance) && (utf16 || selector == "fromCString:" || selector == "fromCString:count:")) {
            const Type* unit = types_.integer(utf16 ? 16 : 8, false);
            const Type* pointer = types_.pointerTo(unit, false);
            requireUnsafe(send, "'string " + selector + "'", "reads memory through a pointer");
            checkArgument(argument, pointer);
            if (send->arguments.size() > 1) {
                checkArgument(send->arguments[1], types_.int64());
            }
            addSend(send, SendKind::stringFromC, selector, unit, types_.string());
            return types_.string();
        }
        const MessageInfo* declared = instance->kind == TypeKind::character ? model_.coreMessage(instance, selector, true) : nullptr;
        if (declared != nullptr) {
            checkArgument(argument, declared->params[0]->type);
            return checkCoreSend(send, instance, selector, true);
        }
        return nullptr;
    }
    if (isStringView(receiver)) {
        if (selector == "at:" && receiver->count == 0) {
            const Type* index = check(argument, types_.int64());
            if (index != types_.error() && !isInteger(decay(index))) {
                error(argument, "sema.typeMismatch", "a byte index is an integer, not '" + typeName(index) + "'");
                return types_.error();
            }
            addSend(send, SendKind::stringByteAt, selector, decay(index), types_.uint8());
            return types_.uint8();
        }
        if (selector == "at:") {
            check(argument, nullptr);
            error(send, "sema.unknownMessage",
                  std::string("'s ") + viewName(receiver) + "' has no integer 'at:'; only 's bytes at: n' is indexed by number");
            return types_.error();
        }
        if (selector == "do:") {
            if (!checkInlinedEach(send, argument, "do:", receiver->inner, true)) {
                return types_.error();
            }
            addSend(send, SendKind::inlineDo, selector, receiver, types_.voidType());
            return types_.voidType();
        }
        return nullptr;
    }
    if (isString(receiver)) {
        if (selector == "startsWith:" || selector == "endsWith:" || selector == "includesSubstring:") {
            checkArgument(argument, types_.string());
            addSend(send, SendKind::stringPredicate, selector, receiver, types_.boolType());
            return types_.boolType();
        }
        if (selector == "utf16Into:") {
            const Type* type = canonical(check(argument, nullptr));
            if (type == types_.error()) {
                return type;
            }
            bool units = type->inner != nullptr && canonical(type->inner) == types_.integer(16, false);
            if (!units || (type->kind != TypeKind::fixedArray && type->kind != TypeKind::slice)) {
                error(argument, "sema.typeMismatch",
                      "'utf16Into:' writes into a fixed array of uint16 (a variable, such as 'buffer: array of: uint16 by: [0 to: 63]') "
                      "or a 'slice of: uint16', not a '" + typeName(type) + "'");
                return types_.error();
            }
            if (type->kind == TypeKind::fixedArray) {
                requireMutable(argument, selector);
            }
            else {
                refuseContractChange(argument, nullptr, selector);
            }
            addSend(send, SendKind::stringUtf16Into, selector, receiver, types_.int64());
            return types_.int64();
        }
        if (selector == "split:") {
            checkArgument(argument, types_.string());
            const Type* result = types_.arrayOf(types_.string());
            addSend(send, SendKind::stringSplit, selector, receiver, result);
            return result;
        }
        if (selector == "join:") {
            checkArgument(argument, types_.arrayOf(types_.string()));
            addSend(send, SendKind::stringJoin, selector, receiver, types_.string());
            return types_.string();
        }
    }
    return nullptr;
}

const Type* Analyzer::checkInterpolatedString(const InterpolatedString* string)
{
    bool valid = true;
    for (const Node* part : string->parts) {
        const Type* type = check(part, nullptr);
        if (type == types_.error()) {
            valid = false;
            continue;
        }
        if (isPayloadEnum(canonical(type)) && !isPrintable(type)) {
            const EnumMemberInfo* member = unprintablePayload(type);
            error(part, "sema.notInterpolatable",
                  "a '" + typeName(type) + "' can't be interpolated into a string: its member '" + member->name + "' carries a '" +
                      typeName(member->payload) + "', which can't be printed");
            valid = false;
            continue;
        }
        if (!isPrintable(type)) {
            error(part, "sema.notInterpolatable",
                  "a '" + typeName(type) + "' can't be interpolated into a string; only strings, numbers, 'bool', 'char' and enums can" +
                      (isOptional(canonical(type)) ? std::string("; unwrap the optional first") : std::string()));
            valid = false;
        }
    }
    return valid ? types_.string() : types_.error();
}

const Type* Analyzer::checkStringBinary(const BinarySend* send, const Type* left)
{
    const std::string& op = send->selector;
    if (isString(left)) {
        const Type* right = check(send->argument, types_.string());
        if (right == types_.error()) {
            return types_.error();
        }
        if (!isString(right)) {
            error(send, "sema.typeMismatch",
                  "'" + op + "' needs two strings, not '" + typeName(right) + "'" + (isPrintable(right) ? "; convert it with 'printString'" : ""));
            return types_.error();
        }
        if (op == "+") {
            addSend(send, SendKind::stringConcat, op, left, types_.string());
            return types_.string();
        }
        if (isComparisonOperator(op)) {
            addSend(send, SendKind::stringCompare, op, left, types_.boolType());
            return types_.boolType();
        }
        error(send->selectorRange, "sema.unknownMessage", "strings support '+' and comparisons, not '" + op + "'");
        return types_.error();
    }
    if (left->kind == TypeKind::character) {
        const Type* right = check(send->argument, left);
        if (right == types_.error()) {
            return types_.error();
        }
        if (right->kind != TypeKind::character || !isComparisonOperator(op)) {
            error(send, "sema.typeMismatch", "characters compare only with characters ('" + op + "' with '" + typeName(right) + "')");
            return types_.error();
        }
        return checkCoreOperator(send, left);
    }
    check(send->argument, nullptr);
    error(send->selectorRange, "sema.unknownMessage", "'" + typeName(left) + "' doesn't understand '" + op + "'");
    return types_.error();
}

// ---------------------------------------------------------------------------
// containers

const Type* Analyzer::checkContainerUnary(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    const Type* type = canonical(receiver);
    if (selector == "count") {
        addSend(send, SendKind::containerCount, selector, type, types_.int64());
        return types_.int64();
    }
    if (selector == "isEmpty") {
        addSend(send, SendKind::containerIsEmpty, selector, type, types_.boolType());
        return types_.boolType();
    }
    if (type->kind == TypeKind::array && (selector == "first" || selector == "last" || selector == "removeLast")) {
        const Type* element = elementOf(type, send, true);
        if (element == nullptr) {
            return types_.error();
        }
        if (selector == "removeLast") {
            checkChangedContainer(send->receiver, selector, "container");
        }
        SendKind kind = selector == "first" ? SendKind::arrayFirst : selector == "last" ? SendKind::arrayLast : SendKind::arrayRemoveLast;
        addSend(send, kind, selector, type, element);
        return element;
    }
    if ((type->kind == TypeKind::dictionary || type->kind == TypeKind::hashtable) && (selector == "keys" || selector == "values")) {
        const Type* value = elementOf(type, send, true);
        if (value == nullptr) {
            return types_.error();
        }
        const Type* result = types_.arrayOf(selector == "keys" ? type->key : value);
        addSend(send, selector == "keys" ? SendKind::dictionaryKeys : SendKind::dictionaryValues, selector, type, result);
        return result;
    }
    return nullptr;
}

const Type* Analyzer::checkContainerKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    (void)expected;
    const std::string& selector = send->selector;
    const Type* type = canonical(receiver);
    const auto& args = send->arguments;
    auto integerIndex = [&](const Node* node) {
        const Type* index = check(node, types_.int64());
        if (index != types_.error() && !isInteger(decay(index))) {
            error(node, "sema.typeMismatch", "an array index is an integer, not '" + typeName(index) + "'");
            return false;
        }
        return index != types_.error();
    };
    auto record = [&](SendKind kind, const Type* result) {
        addSend(send, kind, selector, receiver, result);
        return result;
    };

    if (type->kind == TypeKind::array) {
        if (selector == "at:") {
            const Type* element = elementOf(type, send, true);
            if (!integerIndex(args[0]) || element == nullptr) {
                return types_.error();
            }
            return record(SendKind::containerAt, element);
        }
        if (selector == "at:put:" || selector == "add:") {
            const Node* valueNode = args.back();
            if (selector == "at:put:") {
                integerIndex(args[0]);
            }
            checkChangedContainer(send->receiver, selector, "container");
            const Type* element = elementOf(type, send, false);
            if (element == nullptr) {
                const Type* value = check(valueNode, nullptr);
                if (value == types_.error()) {
                    return value;
                }
                if (value->kind == TypeKind::nilType) {
                    error(valueNode, "sema.cannotInfer", "can't infer an element type from nil; declare the array as 'array of: T?'");
                    return types_.error();
                }
                settleContainer(type, nullptr, value, valueNode);
            }
            else {
                checkArgument(valueNode, element);
            }
            return record(selector == "add:" ? SendKind::containerAdd : SendKind::containerAtPut, types_.voidType());
        }
        if (selector == "swap:with:") {
            const bool first = integerIndex(args[0]);
            const bool second = integerIndex(args[1]);
            checkChangedContainer(send->receiver, selector, "container");
            if (elementOf(type, send, true) == nullptr || !first || !second) {
                return types_.error();
            }
            return record(SendKind::arraySwap, types_.voidType());
        }
        if (selector == "includes:") {
            const Type* element = elementOf(type, send, true);
            if (element == nullptr) {
                return types_.error();
            }
            if (!canBeKey(element)) {
                error(send, "sema.unknownMessage", "'includes:' needs elements that '=' can compare, not '" + typeName(element) + "'");
                return types_.error();
            }
            checkArgument(args[0], element);
            return record(SendKind::containerIncludes, types_.boolType());
        }
    }
    if (type->kind == TypeKind::fixedArray) {
        if (selector == "at:") {
            checkArgument(args[0], type->key);
            return record(SendKind::containerAt, type->inner);
        }
        if (selector == "at:put:") {
            checkArgument(args[0], type->key);
            checkArgument(args[1], type->inner);
            checkChangedContainer(send->receiver, selector, "container");
            return record(SendKind::containerAtPut, types_.voidType());
        }
        if (selector == "swap:with:") {
            checkArgument(args[0], type->key);
            checkArgument(args[1], type->key);
            checkChangedContainer(send->receiver, selector, "container");
            return record(SendKind::arraySwap, types_.voidType());
        }
    }
    if (type->kind == TypeKind::dictionary || type->kind == TypeKind::hashtable) {
        bool isDictionary = type->kind == TypeKind::dictionary;
        const Type* keyType = isDictionary ? types_.string() : (type->pending ? nullptr : type->key);
        auto checkKey = [&](const Node* node) {
            if (keyType != nullptr) {
                checkArgument(node, keyType);
                return keyType;
            }
            return check(node, nullptr);
        };
        if (selector == "at:put:") {
            checkChangedContainer(send->receiver, selector, "container");
            const Type* key = checkKey(args[0]);
            const Type* value = elementOf(type, send, false);
            if (value == nullptr) {
                const Type* given = check(args[1], nullptr);
                settleContainer(type, key, given, args[1]);
            }
            else {
                checkArgument(args[1], value);
            }
            return record(SendKind::containerAtPut, types_.voidType());
        }
        const Type* value = elementOf(type, send, true);
        if (value == nullptr) {
            for (const Node* node : args) {
                check(node, nullptr);
            }
            return types_.error();
        }
        if (selector == "at:") {
            checkKey(args[0]);
            return record(SendKind::containerAt, isOptional(value) ? value : types_.optionalOf(value));
        }
        if (selector == "at:ifAbsent:") {
            checkKey(args[0]);
            const Type* fallback = checkInlinedBranch(args[1], "at:ifAbsent:", value);
            requireAssignable(args[1], fallback, value, "produce");
            return record(SendKind::containerAtIfAbsent, value);
        }
        if (selector == "includesKey:") {
            checkKey(args[0]);
            return record(SendKind::containerIncludes, types_.boolType());
        }
        if (selector == "removeKey:") {
            checkKey(args[0]);
            checkChangedContainer(send->receiver, selector, "container");
            return record(SendKind::containerRemove, types_.voidType());
        }
        if (selector == "keysDo:" || selector == "do:") {
            if (!checkInlinedEach(send, args[0], selector.c_str(), selector == "do:" ? value : type->key, false)) {
                return types_.error();
            }
            return record(SendKind::inlineDo, types_.voidType());
        }
        if (selector == "keysAndValuesDo:") {
            auto literal = nodeCast<BlockLiteral>(args[0]);
            if (literal == nullptr || literal->params.size() != 2) {
                check(args[0], nullptr);
                error(args[0], "sema.inlinedNeedsBlock", "'keysAndValuesDo:' needs a block literal with two parameters, such as '{ [k, v] ... }'");
                return types_.error();
            }
            BlockInfo* info = newBlockInfo(literal, true);
            pushScope(&literal->statements);
            const Type* bound[] = {type->key, value};
            for (size_t i = 0; i < 2; ++i) {
                auto param = static_cast<const BlockParam*>(literal->params[i]);
                LocalInfo* local = declareLocal(param->name, bound[i], param, param->range);
                local->readOnly = true;
                info->params.push_back(local);
                model_.localRefs[param->id] = local;
            }
            checkInlinedBlock(literal, types_.voidType(), false, nullptr, {literal, send, InlinedKind::loop, false, false, nullptr});
            popScope();
            remember(literal, types_.voidType());
            return record(SendKind::inlineDo, types_.voidType());
        }
    }
    if (type->kind == TypeKind::set && !isBitSet(type)) {
        if (selector == "add:" || selector == "remove:") {
            checkChangedContainer(send->receiver, selector, "container");
            const Type* element = elementOf(type, send, false);
            if (element == nullptr) {
                settleContainer(type, nullptr, check(args[0], nullptr), args[0]);
            }
            else {
                checkArgument(args[0], element);
            }
            return record(selector == "add:" ? SendKind::containerAdd : SendKind::containerRemove, types_.voidType());
        }
        if (selector == "includes:") {
            const Type* element = elementOf(type, send, true);
            if (element == nullptr) {
                return types_.error();
            }
            checkArgument(args[0], element);
            return record(SendKind::containerIncludes, types_.boolType());
        }
    }
    if (selector == "do:" && (type->kind == TypeKind::array || type->kind == TypeKind::fixedArray || type->kind == TypeKind::set)) {
        const Type* element = elementOf(type, send, true);
        if (element == nullptr || !checkInlinedEach(send, args[0], "do:", element, true)) {
            return types_.error();
        }
        return record(SendKind::inlineDo, types_.voidType());
    }
    return nullptr;
}

}
