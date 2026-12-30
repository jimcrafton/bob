// Tuples (design §3.6, decision D1): literals, destructuring and `for [k, v] in …`.

#include "analyzerInternal.h"

namespace bob::sema::detail {

// `[a, b]` where a tuple is expected, and `[count: a, name: b]` anywhere. `labels` is null
// for the unnamed form.
const Type* Analyzer::checkTupleLiteral(const Node* literal, const std::vector<Node*>& elements, const std::vector<std::string>* labels,
                                        const Type* expected)
{
    const Type* want = canonical(expected);
    if (isOptional(want)) {
        want = canonical(want->inner);
    }
    if (isTuple(want)) {
        const RecordInfo* tuple = want->record;
        if (elements.size() != tuple->fields.size()) {
            error(literal, "sema.wrongElementCount",
                  "a '" + want->name + "' has " + std::to_string(tuple->fields.size()) + " elements, but this literal has " +
                      std::to_string(elements.size()));
            for (const Node* element : elements) {
                check(element, nullptr);
            }
            return types_.error();
        }
        if (labels != nullptr && tuple->labelled) {
            for (size_t i = 0; i < labels->size(); ++i) {
                if ((*labels)[i] != tuple->fields[i].name) {
                    error(literal, "sema.typeMismatch", "a '" + want->name + "' has its elements in the order " + labelOrder(want) +
                                                            ", but this literal has '" + (*labels)[i] + ":' in place of '" + tuple->fields[i].name + ":'");
                    for (const Node* element : elements) {
                        check(element, nullptr);
                    }
                    return types_.error();
                }
            }
        }
        for (size_t i = 0; i < elements.size(); ++i) {
            checkArgument(elements[i], tuple->fields[i].type);
        }
        addSend(literal, SendKind::tupleLiteral, "", want, want);
        return want;
    }
    std::vector<TupleElement> types;
    bool failed = false;
    for (size_t i = 0; i < elements.size(); ++i) {
        const Type* type = check(elements[i], nullptr);
        if (type->kind == TypeKind::nilType) {
            error(elements[i], "sema.cannotInfer", "can't infer this element's type from nil; declare the tuple's type");
            failed = true;
            continue;
        }
        if (!checkTupleElementType(elements[i], type)) {
            failed = true;
            continue;
        }
        for (size_t j = 0; j < i && !(*labels)[i].empty(); ++j) {
            if ((*labels)[j] == (*labels)[i]) {
                error(elements[i], "sema.invalidTuple", "the tuple already has an element named '" + (*labels)[i] + "'");
                failed = true;
            }
        }
        types.push_back({(*labels)[i], type});
    }
    if (failed) {
        return types_.error();
    }
    const Type* type = types_.tupleOf(types);
    addSend(literal, SendKind::tupleLiteral, "", type, type);
    return type;
}

// `=` and `<>`: element by element, when every element has `=`.
const Type* Analyzer::checkTupleBinary(const BinarySend* send, const Type* left)
{
    const std::string& op = send->selector;
    const Type* right = check(send->argument, left);
    if (right == types_.error()) {
        return types_.error();
    }
    if (op != "=" && op != "<>") {
        error(send->selectorRange, "sema.unknownMessage", "'" + typeName(left) + "' values compare only with '=' and '<>'; a tuple has no ordering");
        return types_.error();
    }
    const Type* common = commonType(left, right);
    if (common == nullptr) {
        error(send, "sema.typeMismatch", "'" + op + "' needs two '" + typeName(left) + "' values, not '" + typeName(right) + "'");
        return types_.error();
    }
    if (const FieldInfo* element = uncomparableElement(common)) {
        error(send->selectorRange, "sema.notComparable",
              "'" + typeName(left) + "' values can't be compared: its element '" + element->name + "' is a '" + typeName(element->type) +
                  "', which has no '='");
        return types_.error();
    }
    addSend(send, SendKind::comparison, op, common, types_.boolType());
    return types_.boolType();
}

std::string Analyzer::labelOrder(const Type* tuple) const
{
    std::string order;
    for (const FieldInfo& field : canonical(tuple)->record->fields) {
        order += (order.empty() ? "" : ", ") + field.name;
    }
    return order;
}

// The pattern's names against the tuple's elements: count, and labels in declaration order.
bool Analyzer::matchPattern(const Node* site, const std::vector<Node*>& pattern, const Type* value)
{
    if (value == types_.error()) {
        return false;
    }
    if (!isTuple(value)) {
        error(site, "sema.notATuple", "only a tuple can be taken apart with '[…]', and this is a '" + typeName(value) + "'");
        return false;
    }
    const RecordInfo* tuple = canonical(value)->record;
    if (pattern.size() != tuple->fields.size()) {
        error(site, "sema.wrongElementCount",
              "a '" + typeName(value) + "' has " + std::to_string(tuple->fields.size()) + " elements, but the pattern names " +
                  std::to_string(pattern.size()) + "; use '_' for the ones to skip");
        return false;
    }
    for (size_t i = 0; i < pattern.size(); ++i) {
        auto element = static_cast<const PatternElement*>(pattern[i]);
        if (element->label.empty()) {
            continue;
        }
        if (!tuple->labelled) {
            error(element->labelRange, "sema.typeMismatch", "the elements of '" + typeName(value) + "' have no names, so the pattern can't use '" +
                                                                element->label + ":'");
            return false;
        }
        if (element->label != tuple->fields[i].name) {
            error(element->labelRange, "sema.typeMismatch",
                  "a '" + typeName(value) + "' has its elements in the order " + labelOrder(value) + ", so this place is '" +
                      tuple->fields[i].name + ":', not '" + element->label + ":'");
            return false;
        }
    }
    return true;
}

// `[x, y] := value;`: each name is assigned when it's a local already, declared otherwise.
void Analyzer::checkDestructuring(const Destructuring* statement)
{
    // `[a, b] := [b, a]`: a bracketed value is the tuple the pattern takes apart.
    const Type* value = nullptr;
    if (auto literal = nodeCast<ArrayLiteral>(statement->value); literal != nullptr && !literal->elements.empty()) {
        std::vector<std::string> unnamed(literal->elements.size());
        value = checkTupleLiteral(literal, literal->elements, &unnamed, nullptr);
        remember(literal, value);
    }
    else {
        value = check(statement->value, nullptr);
    }
    if (inPlainContract()) {
        error(statement, "sema.contractChanges", "a 'pre' or 'post' must not change anything; take the tuple apart outside it");
    }
    if (!matchPattern(statement->value, statement->elements, value)) {
        return;
    }
    const RecordInfo* tuple = canonical(value)->record;
    for (size_t i = 0; i < statement->elements.size(); ++i) {
        auto element = static_cast<const PatternElement*>(statement->elements[i]);
        const Type* type = tuple->fields[i].type;
        if (element->name == "_") {
            continue;
        }
        bool repeated = false;
        for (size_t j = 0; j < i && !repeated; ++j) {
            repeated = static_cast<const PatternElement*>(statement->elements[j])->name == element->name;
        }
        if (repeated) {
            error(element->nameRange, "sema.redeclared", "the pattern already names '" + element->name + "'");
            continue;
        }
        if (LocalInfo* local = lookupLocal(element->name)) {
            model_.localRefs[element->id] = local;
            if (local->readOnly) {
                error(element->nameRange, "sema.assignToReadOnly", "'" + element->name + "' is read-only and can't be assigned");
            }
            requireAssignable(element, type, local->type, "assign");
            noteAssignment(local, type);
            noteBlockValue(local, nullptr);
            continue;
        }
        if (selfField(element->name) != nullptr) {
            error(element->nameRange, "sema.notAssignable",
                  "a pattern declares or assigns locals; '" + element->name + "' is a field, so take the value into a local and assign it");
            continue;
        }
        if (lookupName(element->name).threadLocal != nullptr) {
            error(element->nameRange, "sema.notAssignable",
                  "a pattern declares or assigns locals; '" + element->name + "' is @[threadLocal], so take the value into a local and assign it");
            continue;
        }
        if (lookupName(element->name).constant != nullptr) {
            error(element->nameRange, "sema.assignToConstant", "'" + element->name + "' is a constant and can't be assigned");
            continue;
        }
        LocalInfo* local = declareLocal(element->name, type, element, element->nameRange);
        model_.implicitDeclarations.insert(element->id);
        model_.localRefs[element->id] = local;
        noteBlockValue(local, nullptr);
    }
}

// `for [k, v] in pairs`: read-only names for the elements of each tuple.
void Analyzer::bindLoopPattern(const ForStmt* statement, const Type* element)
{
    if (!matchPattern(statement->iterable, statement->pattern, element)) {
        return;
    }
    const RecordInfo* tuple = canonical(element)->record;
    for (size_t i = 0; i < statement->pattern.size(); ++i) {
        auto name = static_cast<const PatternElement*>(statement->pattern[i]);
        if (name->name == "_") {
            continue;
        }
        LocalInfo* local = declareLocal(name->name, tuple->fields[i].type, name, name->nameRange);
        local->readOnly = true;
        model_.localRefs[name->id] = local;
    }
}

}
