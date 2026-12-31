// Contracts (design §5.6 item 3): `pre { }` and `post { [result] }` sections with
// `check that:`, guards (an `error { }` inside them), `@[contracts: off]`.

#include "analyzerInternal.h"

#include "layout.h"
#include "types.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

std::string contractMessageName(const MessageInfo* message)
{
    if (message->owner != nullptr) {
        return message->owner->name + " " + message->selector;
    }
    if (message->extension != nullptr) {
        return typeName(message->extension->type) + " " + message->selector;
    }
    return message->selector;
}

bool hasBareFail(const Node* node)
{
    auto fail = nodeCast<FailStmt>(node);
    if (fail != nullptr && fail->value == nullptr) {
        return true;
    }
    for (const ast::ChildRef& child : ast::childrenOf(node)) {
        if (hasBareFail(child.node)) {
            return true;
        }
    }
    return false;
}

std::string baseName(const std::string& path)
{
    size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

}

bool Analyzer::contractsSetting(const Node* node, bool& on)
{
    if (node == nullptr) {
        return false;
    }
    for (const Attribute* attribute : node->attributes) {
        if (attribute->name != "contracts") {
            continue;
        }
        auto value = nodeCast<Identifier>(attribute->value);
        if (value != nullptr && (value->name == "on" || value->name == "off")) {
            on = value->name == "on";
            return true;
        }
        if (reportedContracts_.insert(attribute).second) {
            error(attribute, "sema.invalidAttribute", "'@[contracts:]' is 'on' or 'off'");
        }
    }
    return false;
}

bool Analyzer::contractsOn(const MessageInfo* message)
{
    // The innermost setting wins; the build flag only removes, never turning on what the source turned off.
    bool on = true;
    if (!contractsSetting(message->decl, on) && !(message->owner != nullptr && contractsSetting(message->owner->decl, on))) {
        const GenericCopy* copy = message->origin.copy != nullptr ? message->origin.copy : message->owner != nullptr ? message->owner->origin.copy : nullptr;
        on = copy != nullptr ? copy->settings.contracts : unitSettings().contracts;
    }
    return on && !options_.contractsOff;
}

void Analyzer::ensureBuiltinType(const std::string& name, const Node* where)
{
    if (name == "ContractPart" || name == "ContractFailure") {
        if (!lookupName(name)) {
            contractFailureType();
        }
        return;
    }
    if (name == "TraceKind" || name == "TraceStep") {
        if (!lookupName(name)) {
            traceStepType();
        }
        return;
    }
    if (name == "TargetOs" || name == "TargetArchitecture" || name == "TargetProfile") {
        if (!lookupName(name)) {
            targetEnum(name);
        }
        return;
    }
    ensureThreadType(name, where);
    ensureIoType(name, where);
}

const Type* Analyzer::contractFailureType()
{
    if (model_.contractFailureRecord == nullptr) {
        static const char* const parts[] = {"pre", "post"};
        model_.contractPartEnum = builtinEnum("ContractPart", parts, 2);
        auto record = std::make_unique<RecordInfo>();
        record->name = "ContractFailure";
        record->type = types_.addRecord(record.get());
        const std::pair<const char*, const Type*> fields[] = {
            {"part", model_.contractPartEnum->type}, {"text", types_.string()}, {"line", types_.int32()}, {"column", types_.int32()}};
        for (const auto& [name, type] : fields) {
            FieldInfo field;
            field.name = name;
            field.type = type;
            field.index = static_cast<uint32_t>(record->fields.size());
            record->fields.push_back(field);
        }
        record->resolved = true;
        model_.contractFailureRecord = std::move(record);
    }
    return model_.contractFailureRecord->type;
}

void Analyzer::checkContractSection(MessageInfo* message, const ContractSection* section)
{
    auto block = nodeCast<BlockLiteral>(section->block);
    if (block == nullptr) {
        return;
    }
    const char* part = section->isPost ? "post" : "pre";
    const ClassInfo* owner = message->owner;
    if (!section->isPost && owner != nullptr && !owner->isProtocol && message->isInstance) {
        const MessageInfo* base = owner->superclass != nullptr ? owner->superclass->lookup(message->selector) : nullptr;
        for (const ClassInfo* protocol : owner->conformedProtocols()) {
            base = base != nullptr ? base : protocol->lookup(message->selector);
        }
        if (base != nullptr) {
            error(section, "sema.preOnOverride",
                  "'" + contractMessageName(message) + "' stands in for '" + contractMessageName(base) +
                      "', so it can't demand more of its callers with a 'pre'; check in the body and fail instead");
        }
    }
    const ErrorSection* guard = guardOf(section);
    bool active = guard != nullptr || contractsOn(message);
    if (section->isPost) {
        message->postActive = active;
    }
    else {
        message->preActive = active;
    }
    BlockInfo* info = newBlockInfo(block, true);
    FunctionContext saved = context_;
    context_.contractPart = section->isPost ? 2 : 1;
    context_.inGuard = false;
    context_.checksEnabled = active;
    context_.guardBlock = nullptr;
    context_.guardLocal = nullptr;
    context_.caught = nullptr;

    if (section->isPost && !block->params.empty()) {
        auto param = static_cast<const BlockParam*>(block->params[0]);
        if (message->returnType == types_.voidType()) {
            error(param, "sema.postResult", "'" + message->selector + "' has no result, so its 'post' has no '[" + param->name + "]'");
        }
        else {
            if (param->type != nullptr) {
                const Type* declared = resolveType(param->type);
                if (declared != types_.error() && canonical(declared) != canonical(message->returnType)) {
                    error(param, "sema.typeMismatch", "the 'post' parameter is the result, a '" + typeName(message->returnType) + "'");
                }
            }
            LocalInfo* result = declareLocal(param->name, message->returnType, param, param->range);
            result->isParameter = true;
            result->readOnly = true;
            info->params.push_back(result);
            model_.localRefs[param->id] = result;
            message->resultLocal = result;
        }
    }

    auto guardLiteral = guard != nullptr ? nodeCast<BlockLiteral>(guard->block) : nullptr;
    LocalInfo* bound = nullptr;
    if (guardLiteral != nullptr) {
        BlockInfo* guardInfo = newBlockInfo(guardLiteral, true);
        if (!guardLiteral->params.empty()) {
            auto param = static_cast<const BlockParam*>(guardLiteral->params[0]);
            const Type* type = contractFailureType();
            if (param->type != nullptr) {
                const Type* declared = resolveType(param->type);
                if (declared != types_.error() && canonical(declared) != type) {
                    error(param, "sema.typeMismatch", "a guard's parameter is the 'ContractFailure'");
                }
            }
            pushScope();
            bound = declareLocal(param->name, type, param, param->range);
            popScope();
            bound->readOnly = true;
            guardInfo->params.push_back(bound);
            model_.localRefs[param->id] = bound;
        }
        else if (hasBareFail(guardLiteral)) {
            pushScope();
            bound = declareLocal(" failure", contractFailureType(), guard, guard->range);
            popScope();
            bound->readOnly = true;
            guardInfo->params.push_back(bound);
        }
        context_.guardBlock = guardLiteral;
        context_.guardLocal = bound;
    }

    for (const Node* statement : block->statements) {
        if (statement->kind != NodeKind::errorSection) {
            checkStatement(statement);
        }
    }
    if (guardLiteral != nullptr) {
        context_.inGuard = true;
        context_.caught = bound;
        pushScope();
        if (bound != nullptr) {
            scopes_.back()[bound->name] = bound;
        }
        checkStatements(guardLiteral->statements);
        popScope();
        if (!alwaysReturns(guardLiteral->statements)) {
            error(guard->range, "sema.guardMustLeave",
                  std::string("a guard's 'error' block runs when a check of the '") + part +
                      "' is false, so it must 'fail' or 'return' on every path");
        }
    }
    context_ = saved;
}

// The locals pre declares, at offsets in the frame its exported function shares with
// post. Each slot is word-aligned so it also fits a box pointer.
void Analyzer::layOutContractFrame(MessageInfo* message, size_t first)
{
    uint64_t size = 0;
    uint64_t align = 8;
    for (size_t i = first; i < message->locals.size(); ++i) {
        const LocalInfo* local = message->locals[i];
        uint64_t slotAlign = std::max<uint64_t>({alignmentOf(local->type), 8, local->align});
        size = (size + slotAlign - 1) / slotAlign * slotAlign;
        message->frameLocals.push_back(local);
        message->frameOffsets.push_back(size);
        size += std::max<uint64_t>(sizeOf(local->type), 8);
        align = std::max(align, slotAlign);
    }
    message->frameSize = (size + align - 1) / align * align;
    message->frameAlign = align;
}

// The contracts of the protocol messages a class message implements and of the
// messages it overrides are checked inside it (design §5.6 item 3, decision 6).
void Analyzer::collectInheritedContracts(MessageInfo* message)
{
    const ClassInfo* owner = message->owner;
    if (owner == nullptr || owner->isProtocol || message->self == nullptr || message->isGenerated() || message->isInit) {
        return;
    }
    std::vector<MessageInfo*> candidates;
    for (const ClassInfo* protocol : owner->conformedProtocols()) {
        auto own = protocol->methods.find(message->selector);
        if (message->isInstance && own != protocol->methods.end()) {
            candidates.push_back(own->second);
        }
    }
    std::vector<const ClassInfo*> bases;
    for (const ClassInfo* base = owner->superclass; base != nullptr; base = base->superclass) {
        bases.insert(bases.begin(), base);
    }
    for (const ClassInfo* base : bases) {
        auto own = base->methods.find(message->selector);
        if (message->isInstance && own != base->methods.end() && own->second->owner == base) {
            candidates.push_back(own->second);
        }
    }
    for (const MessageInfo* each = message->overridden; each != nullptr; each = each->overridden) {
        candidates.insert(candidates.begin(), const_cast<MessageInfo*>(each));
    }
    for (MessageInfo* candidate : candidates) {
        if (candidate == message ||
            std::find(message->inheritedContracts.begin(), message->inheritedContracts.end(), candidate) != message->inheritedContracts.end()) {
            continue;
        }
        ensureChecked(candidate);
        bool imported = candidate->imported || (candidate->owner != nullptr && candidate->owner->origin.module != nullptr);
        if (imported ? !candidate->exportedPre && !candidate->exportedPost : candidate->pre == nullptr && candidate->post == nullptr) {
            continue;
        }
        message->inheritedContracts.push_back(candidate);
        // A guard of the inherited contract fails out of this message too.
        if (candidate->contractFails && candidate->failureType != nullptr && message->declaresFailure() &&
            !failureConforms(candidate->failureType, message->failureType)) {
            error(message->failureSite != nullptr ? message->failureSite->range : message->decl->selectorRange, "sema.declaredFailure",
                  "'" + contractMessageName(message) + "' is " + declaredFailure(message) + ", but the contract it takes over from '" +
                      contractMessageName(candidate) + "' fails with '" + typeName(candidate->failureType) + "'");
        }
        if (candidate->contractFails && candidate->failureType != nullptr && !message->failureFixed) {
            mergeFailure(message->failureType, message->failureSite, candidate->failureType, message->decl,
                         "'" + contractMessageName(message) + "'");
        }
    }
}

const Type* Analyzer::checkContractCheck(const KeywordSend* send)
{
    if (context_.inGuard) {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        error(send->receiver, "sema.checkOutsideContract", "a guard's 'error' block runs once a check is false; it can't 'check that:' itself");
        return types_.error();
    }
    checkCondition(send->arguments[0], "check that:");
    ContractCheck info;
    info.isPost = context_.contractPart == 2;
    info.inBody = context_.contractPart == 0;
    if (send->arguments.size() == 2) {
        auto because = nodeCast<StringLiteral>(send->arguments[1]);
        if (because == nullptr) {
            check(send->arguments[1], nullptr);
            error(send->arguments[1], "sema.invalidCheck", "'because:' takes a string literal, the text a failed check reports");
        }
        else {
            info.text = because->value;
        }
    }
    else if (options_.source != nullptr) {
        info.text = std::string(placeOf(model_, options_.source, send->arguments[0]->range).text);
    }
    if (options_.source != nullptr) {
        const SourcePlace place = placeOf(model_, options_.source, send->range);
        info.file = baseName(place.file->path());
        info.line = place.at.line;
        info.column = place.at.column;
    }
    info.message = context_.message != nullptr ? contractMessageName(context_.message) : "";
    if (info.inBody) {
        // An assertion obeys the same switches as a plain contract check.
        info.enabled = context_.message == nullptr || contractsOn(context_.message);
    }
    else {
        info.enabled = context_.checksEnabled;
        info.guard = context_.guardBlock;
        info.bound = context_.guardLocal;
    }
    model_.contractChecks[send->id] = std::move(info);
    addSend(send, SendKind::contractCheck, send->selector, types_.boolType(), types_.voidType());
    return types_.voidType();
}

}
