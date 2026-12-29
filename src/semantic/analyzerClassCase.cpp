// `case` over objects (docs/semantics.md "`case` over classes"): each entry names a class or a
// protocol and takes the objects no earlier entry took. A caught error's `case`
// (analyzerFailures.cpp) counts what is covered the same way.

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

ClassCoverage::ClassCoverage(const SemanticModel& model, const std::vector<const Type*>& known) : model_(model)
{
    for (const Type* each : known) {
        const ClassInfo* info = canonical(each)->classInfo;
        known_.push_back(info->blankNumber != 0 ? info->superclass : info);   // a blank's object can be of any class it can be filled in with
    }
}

bool ClassCoverage::isTaken(const ClassInfo* info) const
{
    return takenBy(info) != nullptr;
}

const ClassInfo* ClassCoverage::takenBy(const ClassInfo* info) const
{
    for (const ClassInfo* label : labels_) {
        const bool takesAll = std::any_of(known_.begin(), known_.end(), [&](const ClassInfo* each) { return each->isKindOf(label); });
        if (takesAll || info->isKindOf(label)) {
            return label;
        }
    }
    return nullptr;
}

bool ClassCoverage::isPossible(const ClassInfo* info) const
{
    return !info->isProtocol && !info->isAbstract() && std::all_of(known_.begin(), known_.end(), [&](const ClassInfo* each) { return info->isKindOf(each); });
}

// Classes of other modules that this unit can't see, below an open class or one with private subclasses, or
// implementing a protocol that crosses modules.
bool ClassCoverage::hasUnseen(const ClassInfo* info) const
{
    if (info->isProtocol) {
        return !isTaken(info) && (info->origin.module != nullptr || info->origin.exported);
    }
    const std::vector<const ClassInfo*> family = info->withSubclasses();
    return std::any_of(family.begin(), family.end(), [&](const ClassInfo* each) { return (each->hidden.any || each->isOpen) && !isTaken(each); });
}

ClassCoverage::Reach ClassCoverage::reach(const ClassInfo* label) const
{
    bool exists = false;
    for (const auto& each : model_.classes) {
        if (isPossible(each.get()) && each->isKindOf(label)) {
            exists = true;
            if (!isTaken(each.get())) {
                return Reach::some;
            }
        }
    }
    // A protocol can be named without a class that implements it.
    const bool related = std::all_of(known_.begin(), known_.end(), [&](const ClassInfo* each) { return each->isKindOf(label) || label->isKindOf(each); });
    // And a blank with a class can be filled in with any of them.
    if ((label->isProtocol || label->blankNumber != 0) && related) {
        return isTaken(label) ? Reach::taken : Reach::some;
    }
    const bool classesApart = std::any_of(known_.begin(), known_.end(), [&](const ClassInfo* each) {
        return !each->isProtocol && !label->isProtocol && !each->isKindOf(label) && !label->isKindOf(each);
    });
    const bool unseen = std::all_of(known_.begin(), known_.end(), [&](const ClassInfo* each) { return hasUnseen(each); });
    if (!classesApart && unseen && hasUnseen(label)) {
        return Reach::some;
    }
    return exists ? Reach::taken : Reach::never;
}

void ClassCoverage::take(const ClassInfo* label)
{
    labels_.push_back(label);
}

std::vector<const ClassInfo*> ClassCoverage::missing() const
{
    std::vector<const ClassInfo*> result;
    for (const auto& each : model_.classes) {
        if (isPossible(each.get()) && !isTaken(each.get())) {
            result.push_back(each.get());
        }
    }
    return result;
}

bool ClassCoverage::isOpen() const
{
    if (std::any_of(known_.begin(), known_.end(), [&](const ClassInfo* each) { return isTaken(each); })) {
        return false;
    }
    const bool onlyProtocols = std::all_of(known_.begin(), known_.end(), [](const ClassInfo* each) { return each->isProtocol; });
    return onlyProtocols || std::all_of(known_.begin(), known_.end(), [&](const ClassInfo* each) { return hasUnseen(each); });
}

std::string ClassCoverage::describeMissing() const
{
    const std::vector<const ClassInfo*> classes = missing();
    std::string names;
    for (size_t i = 0; i < classes.size() && i < 5; ++i) {
        names += (names.empty() ? "" : ", ") + classes[i]->name;
    }
    if (classes.size() > 5) {
        names += ", …";
    }
    if (isOpen()) {
        names += (names.empty() ? "" : ", and ") + std::string("any other class that is a '") + known_.front()->name + "'";
    }
    return names;
}

std::string ClassCoverage::describeKnown() const
{
    std::string text;
    for (const ClassInfo* each : known_) {
        text += (text.empty() ? "'" : " that's also a '") + each->name + "'";
    }
    return text;
}

// The type a label names; the error type when it was reported, null when it isn't a type.
const Type* Analyzer::caseLabelType(const Node* label)
{
    const std::string name = dottedName(label);
    typeNames_.insert(label);
    const Type* meta = !name.empty() && isTypeName(name) ? check(label, nullptr) : nullptr;
    if (meta == nullptr || meta == types_.error()) {
        return meta;
    }
    return meta->kind == TypeKind::meta && meta->instance != nullptr ? canonical(meta->instance) : nullptr;
}

void Analyzer::reportTakenLabel(const Node* label, const ClassInfo* info, const ClassCoverage& coverage)
{
    const ClassInfo* by = coverage.takenBy(info);
    error(label, "sema.overlappingCaseLabels",
          by == nullptr ? "nothing is left for this entry: earlier ones take every '" + info->name + "'"
          : by == info  ? "an earlier entry takes every '" + info->name + "'"
                        : "nothing is left for this entry: '" + by->name + "' takes every '" + info->name + "' first; put the more specific entry before it");
}

// `Circle: { [c] … }`: the object, as what the entry names. With several labels it's only what it was before.
LocalInfo* Analyzer::bindCaseObject(const BlockLiteral* body, const Type* named, const std::vector<const Type*>& known)
{
    auto param = static_cast<const BlockParam*>(body->params.front());
    if (body->params.size() > 1) {
        error(body->params[1], "sema.invalidCaseBinding", "an entry that names a type binds at most one value, the object");
    }
    const bool usesName = named != nullptr && (!isClass(named) || !named->classInfo->isProtocol);
    const Type* type = usesName ? named : known.empty() ? types_.error() : known.front();
    if (param->type != nullptr) {
        const Type* declared = resolveType(param->type);
        if (declared != types_.error() && type != types_.error() && canonical(declared) != canonical(type)) {
            error(param, "sema.typeMismatch", "it's a '" + typeName(type) + "' here");
        }
    }
    LocalInfo* local = declareLocal(param->name, type, param, param->range);
    local->readOnly = true;
    model_.localRefs[param->id] = local;
    if (isClass(type)) {
        addFacts({{local, named != nullptr ? named : type}});
        for (const Type* each : known) {
            addFacts({{local, each}});
        }
    }
    return local;
}

void Analyzer::checkClassCase(const CaseStmt* statement, const Type* subject, const LocalInfo* caught)
{
    std::vector<const Type*> known{canonical(subject)};
    if (auto reads = model_.supportedReads.find(statement->subject->id); reads != model_.supportedReads.end()) {
        known = reads->second;
    }
    ClassCoverage coverage(model_, known);
    const Node* read = statement->subject;
    const LocalInfo* local = read->kind == NodeKind::identifier || read->kind == NodeKind::selfExpr ? model_.localOf(read) : nullptr;

    for (const Node* node : statement->entries) {
        auto entry = nodeCast<CaseEntry>(node);
        if (entry == nullptr) {
            continue;
        }
        std::vector<CaseRange> ranges;
        const Type* named = nullptr;
        for (const Node* label : entry->labels) {
            const Type* type = caseLabelType(label);
            if (type == types_.error()) {
                named = entry->labels.size() == 1 ? type : named;
                continue;
            }
            if (type == nullptr) {
                error(label, "sema.caseLabelNotType", "'" + typeName(subject) + "' is a " + (canonical(subject)->classInfo->isProtocol ? "protocol" : "class") +
                                                          ", so each entry of this 'case' names a class or a protocol");
                named = entry->labels.size() == 1 ? types_.error() : named;
                continue;
            }
            named = entry->labels.size() == 1 ? type : nullptr;
            const ClassCoverage::Reach reach = isClass(type) ? coverage.reach(type->classInfo) : ClassCoverage::Reach::never;
            if (reach != ClassCoverage::Reach::some && isClass(type) && caught == nullptr && isInFilledCopy()) {
                ranges.push_back({0, 0, type->classInfo});
                continue;
            }
            if (reach == ClassCoverage::Reach::never) {
                if (caught != nullptr) {
                    error(label, "sema.neverFailsWith",
                          "'" + caught->name + "' is never a '" + typeName(type) + "' here; it can be a '" + typeName(known.front()) + "'");
                }
                else {
                    error(label, "sema.neverSupports", "no " + coverage.describeKnown() + " is a '" + typeName(type) + "'" +
                              (isClass(type) && type->classInfo->isAbstract() ? "; " + abstractText(type->classInfo) + ", and no class below it can be constructed" : ""));
                }
                continue;
            }
            if (reach == ClassCoverage::Reach::taken) {
                reportTakenLabel(label, type->classInfo, coverage);
                continue;
            }
            coverage.take(type->classInfo);
            const bool takesAll = std::any_of(known.begin(), known.end(), [&](const Type* each) { return canWiden(each, type); });
            ranges.push_back({0, 0, takesAll ? nullptr : type->classInfo});
        }
        model_.caseRanges[entry->id] = ranges;
        auto body = nodeCast<BlockLiteral>(entry->body);
        if (body == nullptr) {
            continue;
        }
        beginBranch();
        pushScope(&body->statements);
        if (!body->params.empty()) {
            newBlockInfo(body, true)->params.push_back(bindCaseObject(body, named, known));
        }
        if (named != nullptr && isClass(named)) {
            addFacts({{local, named}});   // after newBlockInfo, which starts the branch over
        }
        checkCaseBody(statement, body->statements);
        popScope();
    }

    const std::string missing = coverage.describeMissing();
    if (missing.empty()) {
        model_.exhaustiveCases.insert(statement->id);
    }
    if (statement->elseBody != nullptr) {
        beginBranch();
        checkCaseElse(statement);
    }
    else if (!missing.empty()) {
        error(statement, "sema.caseNotExhaustive",
              "this 'case' doesn't cover every '" + typeName(known.front()) + "' (missing: " + missing + "); add the missing entries, a last entry '" +
                  typeName(known.front()) + ":' for the rest, or an 'else'");
    }
}

}
