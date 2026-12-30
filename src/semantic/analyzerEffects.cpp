// `@[noalloc]` (proposals §1): every message's allocation effect.
//
// Each function with a body gets a summary: what in it allocates or touches a reference
// count (the first such thing), the messages it calls, and the blocks it runs. A block
// parameter it runs is pass-through (proposals §1.9): the message allocates only if the
// block it's given does, which its callers check. Effects then spread from callee to
// caller until nothing changes, so recursion converges.
//
// A message whose whole call tree is clean, and that runs none of its block parameters,
// can't drop a reference while it runs, so its reads are borrowed: it and its block
// functions are compiled without retains or releases (SemanticModel::borrowedMessages).

#include "analyzerInternal.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace bob::sema::detail {

// ---------------------------------------------------------------------------
// attributes

void Analyzer::applyNoalloc(MessageInfo* message, const MessageDecl* decl, bool byDefault)
{
    const Attribute* noalloc = nullptr;
    const Attribute* allocates = nullptr;
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "noalloc") {
            noalloc = attribute;
        }
        else if (attribute->name == "allocates") {
            allocates = attribute;
        }
    }
    for (const Attribute* attribute : {noalloc, allocates}) {
        if (attribute != nullptr && attribute->value != nullptr) {
            error(attribute, "sema.invalidAttribute", "'@[" + attribute->name + "]' takes no value");
        }
    }
    if (noalloc != nullptr && allocates != nullptr) {
        error(allocates, "sema.invalidAttribute", "a message is @[noalloc] or @[allocates], not both");
    }
    if (message->compileTimeOnly) {
        if (noalloc != nullptr) {
            error(noalloc, "sema.invalidAttribute", "a @[compiletime] message runs in the compiler, so '@[noalloc]' doesn't apply");
        }
        return;
    }
    message->noalloc = noalloc != nullptr || (allocates == nullptr && byDefault);
    if (message->isInterrupt) {
        if (allocates != nullptr) {
            error(allocates, "sema.invalidAttribute", "an interrupt handler is always @[noalloc]: an interrupt can arrive in the middle of an allocation");
        }
        message->noalloc = true;
    }
}

void Analyzer::inheritNoalloc(ClassInfo* info)
{
    auto require = [&](MessageInfo* message, const std::string& what) {
        if (message == nullptr || message->noalloc || message->compileTimeOnly) {
            return;
        }
        if (message->imported || message->owner != info) {
            if (message->imported) {
                error(info->decl->nameRange, "sema.overrideMismatch",
                      "'" + info->name + "' gets '" + message->selector + "' from module code that isn't @[noalloc], but " + what +
                          " is; define '" + message->selector + "' in '" + info->name + "'");
            }
            return;
        }
        if (message->decl != nullptr && hasAttribute(message->decl, "allocates")) {
            error(message->decl->selectorRange, "sema.overrideMismatch",
                  "'" + message->selector + "' implements " + what + ", which is @[noalloc], so it can't be @[allocates]");
            return;
        }
        message->noalloc = true;
    };
    if (info->isProtocol) {
        return;
    }
    if (info->superclass != nullptr) {
        for (MessageInfo* message : info->methodList) {
            const MessageInfo* inherited = info->superclass->lookup(message->selector);
            if (inherited != nullptr && inherited != message && inherited->noalloc) {
                require(message, "'" + inherited->owner->name + " " + message->selector + "'");
            }
        }
        for (MessageInfo* message : info->classMethodList) {
            const MessageInfo* inherited = message->overridden;
            if (inherited != nullptr && inherited->noalloc) {
                require(message, "'" + inherited->owner->name + " " + message->selector + "'");
            }
        }
    }
    for (const ClassInfo* protocol : info->conformedProtocols()) {
        for (const MessageInfo* declared : protocol->methodList) {
            if (!declared->noalloc) {
                continue;
            }
            MessageInfo* found = info->lookup(declared->selector);
            if (found != nullptr && found != declared && found->owner != nullptr && !found->owner->isProtocol) {
                require(found, "'" + protocol->name + " " + declared->selector + "'");
            }
        }
    }
}

namespace {

const char* const allocatesCode = "sema.noalloc.allocates";
const char* const heapObjectCode = "sema.noalloc.heapObject";
const char* const unknownTargetCode = "sema.noalloc.unknownTarget";

struct Reason {
    const Node* site = nullptr;
    std::string what;
    const char* code = allocatesCode;
    // A call of `via`, which may allocate (then `what` and `code` come from it).
    const MessageInfo* via = nullptr;
};

// A block passed where a callee takes one: from the caller's parameter `param`, or
// (param < 0) from somewhere unknown, which allocates if any target runs it.
struct PassedBlock {
    const Node* site = nullptr;
    std::vector<const MessageInfo*> targets;
    size_t argument = 0;
    int param = -1;
    std::string selector;
};

struct Summary {
    std::optional<Reason> own;
    std::vector<std::pair<const Node*, const MessageInfo*>> calls;
    std::vector<bool> runs;
    std::vector<PassedBlock> passed;
    // Non-inlined block literals in it (not @[noalloc] ones, which are checked on their own).
    std::vector<const BlockInfo*> blocks;
};

// A `@[noalloc]`-typed block literal, checked as a function of its own.
struct LiteralJob {
    const BlockInfo* info = nullptr;
    const MessageInfo* enclosing = nullptr;
    Summary summary;
};

bool hasBody(const MessageInfo* message)
{
    return message->decl != nullptr && nodeCast<StatementGroup>(message->decl->body) != nullptr && !message->imported &&
           !message->compileTimeOnly;
}

bool bodilessMayAllocate(const MessageInfo* target)
{
    if (target->isCopy) {
        return true;
    }
    if (target->accessorField != nullptr) {
        return needsCleanup(target->accessorField->type);
    }
    if (target->externImport || target->imported) {
        return !target->noalloc;
    }
    return !target->compileTimeOnly;
}

std::string displayName(const MessageInfo* message)
{
    if (message->owner != nullptr) {
        return message->owner->name + " " + message->selector;
    }
    return message->selector;
}

std::string bodilessReason(const MessageInfo* target)
{
    if (target->isCopy) {
        return "copies the object (a new heap object)";
    }
    if (target->accessorField != nullptr) {
        return "'" + target->selector + "', the generated accessor of '" + target->accessorField->name + "', retains or stores a reference";
    }
    if (target->externImport) {
        return "calls the C function '" + target->selector + "', which isn't declared @[noalloc]";
    }
    if (target->imported) {
        std::string module = target->origin.module != nullptr ? " of module '" + target->origin.module->name + "'" : std::string();
        return "calls '" + displayName(target) + "'" + module + ", which isn't declared @[noalloc] there";
    }
    return "calls '" + displayName(target) + "', whose code isn't known here";
}

const Node* stripAttributes(const Node* node)
{
    while (auto attributed = nodeCast<AttributedExpr>(node)) {
        node = attributed->expression;
    }
    return node;
}


class Effects {
public:
    Effects(SemanticModel& model, DiagnosticEngine& diagnostics, const std::unordered_set<const MessageInfo*>& reported)
        : model_(model), diagnostics_(diagnostics), reported_(reported)
    {
    }

    void run()
    {
        for (const auto& [statement, object] : model_.stackObjects) {
            if (object.allocation != nullptr) {
                stackAllocations_.insert(object.allocation->id);
            }
        }
        for (const auto& message : model_.messages) {
            if (hasBody(message.get())) {
                summaries_[message.get()] = summarize(message.get(), nullptr);
            }
        }
        for (size_t i = 0; i < literals_.size(); ++i) {
            literals_[i].summary = summarize(literals_[i].enclosing, literals_[i].info);
        }
        spreadRuns();
        for (auto& [message, summary] : summaries_) {
            resolvePassed(summary);
        }
        for (LiteralJob& job : literals_) {
            resolvePassed(job.summary);
        }
        spreadEffects();
        record();
        report();
        borrow();
    }

private:
    // ---- summaries

    Summary summarize(const MessageInfo* message, const BlockInfo* literal)
    {
        message_ = message;
        literal_ = literal;
        summary_ = Summary{};
        summary_.runs.assign(message->params.size(), false);
        definitions_.clear();
        reassigned_.clear();
        const Node* root = literal != nullptr ? static_cast<const Node*>(literal->node) : message->decl->body;
        collectDefinitions(message->decl->body);
        if (literal != nullptr) {
            for (const Node* statement : literal->node->statements) {
                visit(statement);
            }
        }
        else {
            visit(root);
            for (const MessageInfo* contract : message->inheritedContracts) {
                if (contract->imported) {
                    if (!contract->noalloc) {
                        note({message->decl, "runs the contract of '" + displayName(contract) + "', from another module, which isn't @[noalloc]",
                              unknownTargetCode});
                    }
                    continue;
                }
                if (contract->decl != nullptr && contract->decl->body != nullptr) {
                    visit(contract->decl->body);
                }
            }
        }
        return std::move(summary_);
    }

    // What every local of the message is set to: its declaration's initializer and the
    // values assigned to it (null: the type's default), to tell which blocks are known.
    void collectDefinitions(const Node* node)
    {
        if (node == nullptr) {
            return;
        }
        if (auto decl = nodeCast<VariableDecl>(node)) {
            if (const LocalInfo* local = model_.localOf(decl)) {
                definitions_[local].push_back(decl->initializer);
            }
        }
        else if (auto assignment = nodeCast<Assignment>(node)) {
            if (const LocalInfo* local = model_.localOf(assignment->target)) {
                definitions_[local].push_back(assignment->value);
                if (model_.implicitDeclarations.count(assignment->id) == 0) {
                    reassigned_.insert(local);
                }
            }
        }
        for (const ChildRef& child : childrenOf(node)) {
            collectDefinitions(child.node);
        }
    }

    void note(Reason reason)
    {
        if (!summary_.own) {
            summary_.own = std::move(reason);
        }
    }

    // Whether a block value is known not to allocate: a literal (its body is part of this
    // function's check), a @[noalloc] block, or a variable only ever set to those; the
    // message's own parameters it may be are added to `params`.
    bool knownBlock(const Node* node, std::vector<size_t>& params, int depth = 0)
    {
        node = stripAttributes(node);
        if (node == nullptr || depth > 8) {
            return node == nullptr;
        }
        if (node->kind == NodeKind::blockLiteral) {
            return true;
        }
        const Type* type = canonical(model_.typeOf(node));
        if (type != nullptr && isBlock(type) && type->noalloc) {
            return true;
        }
        if (node->kind != NodeKind::identifier) {
            return false;
        }
        const LocalInfo* local = model_.localOf(node);
        if (local == nullptr) {
            return false;
        }
        auto param = std::find(message_->params.begin(), message_->params.end(), local);
        if (param != message_->params.end()) {
            // A @[noalloc] literal may outlive the call, so it can't rely on its caller's blocks.
            if (literal_ != nullptr) {
                return false;
            }
            params.push_back(static_cast<size_t>(param - message_->params.begin()));
            return true;
        }
        auto found = definitions_.find(local);
        if (found == definitions_.end() || model_.boxedLocals.count(local) != 0) {
            return false;
        }
        for (const Node* value : found->second) {
            if (value != nullptr && !knownBlock(value, params, depth + 1)) {
                return false;
            }
        }
        return true;
    }

    void visit(const Node* node)
    {
        if (node == nullptr) {
            return;
        }
        switch (node->kind) {
        case NodeKind::blockLiteral:
            if (!blockLiteral(static_cast<const BlockLiteral*>(node))) {
                return;
            }
            break;
        case NodeKind::interpolatedString:
            note({node, "makes a string"});
            break;
        case NodeKind::identifier:
        case NodeKind::selfExpr:
            variableRead(node);
            break;
        case NodeKind::fieldAccess: {
            if (auto variable = model_.selfFieldRefs.find(node->id); variable != model_.selfFieldRefs.end()) {
                fieldRead(node, variable->second);
                break;
            }
            auto field = model_.fieldRefs.find(node->id);
            if (field != model_.fieldRefs.end()) {
                fieldRead(node, field->second);
            }
            break;
        }
        case NodeKind::variableDecl:
            if (auto object = model_.defaultObjects.find(node->id); object != model_.defaultObjects.end()) {
                objectCreation(node, object->second);
            }
            break;
        case NodeKind::assignment:
            assignment(static_cast<const Assignment*>(node));
            return;
        case NodeKind::returnStmt:
            for (const Node* value : static_cast<const ReturnStmt*>(node)->values) {
                handOver(value, "returns a reference, which its caller then owns");
            }
            break;
        case NodeKind::failStmt:
            handOver(static_cast<const FailStmt*>(node)->error(), "fails with a reference, which its caller then owns");
            break;
        case NodeKind::destructuring:
            for (const Node* element : static_cast<const Destructuring*>(node)->elements) {
                const LocalInfo* local = model_.localOf(element);
                if (local != nullptr && needsCleanup(local->type) && model_.implicitDeclarations.count(element->id) == 0 &&
                    model_.stackOnlyLocals.count(local) == 0) {
                    note({element, "assigns '" + local->name + "' again (releasing what it held may free it)"});
                }
            }
            break;
        case NodeKind::unarySend:
        case NodeKind::binarySend:
        case NodeKind::keywordSend:
        case NodeKind::arrayLiteral:
        case NodeKind::tupleLiteral:
            if (const SendInfo* send = model_.sendOf(node)) {
                sendEffect(node, *send);
            }
            if (const KeywordSend* setter = model_.writeBackOf(node)) {
                sendEffect(setter, *model_.sendOf(setter));
            }
            break;
        default:
            break;
        }
        if (model_.constantRefs.count(node->id) != 0 || model_.compileTimeNodes.count(node->id) != 0) {
            const Type* type = canonical(model_.typeOf(node));
            if (needsCleanup(type) && !isString(type)) {
                note({node, "copies a constant '" + typeName(type) + "', which is built where it's used"});
            }
        }
        for (const ChildRef& child : childrenOf(node)) {
            visit(child.node);
        }
    }

    // False when the body is checked on its own (a @[noalloc] literal).
    bool blockLiteral(const BlockLiteral* literal)
    {
        const BlockInfo* info = model_.blockOf(literal);
        if (info == nullptr || info->inlined || model_.cFunctionBlocks.count(info) != 0) {
            return true;
        }
        if (model_.stackBlocks.count(info) == 0) {
            auto why = model_.blockEscapes.find(info);
            note({literal, "makes a closure, a heap object" + (why != model_.blockEscapes.end() && !why->second.empty() ? " (" + why->second + ")" : std::string()),
                  heapObjectCode});
        }
        const Type* type = canonical(info->type);
        if (type != nullptr && isBlock(type) && type->result != nullptr && needsCleanup(type->result)) {
            note({literal, "is a block that answers a reference, which its caller then owns"});
        }
        if (info != literal_ && type != nullptr && type->noalloc) {
            literals_.push_back({info, message_, {}});
            return false;
        }
        summary_.blocks.push_back(info);
        return true;
    }

    void variableRead(const Node* node)
    {
        auto field = model_.selfFieldRefs.find(node->id);
        if (field != model_.selfFieldRefs.end()) {
            fieldRead(node, field->second);
            return;
        }
        const LocalInfo* local = model_.localOf(node);
        if (local == nullptr || !needsCleanup(local->type)) {
            return;
        }
        if (local->ownership != Ownership::strong) {
            note({node, std::string("reads ") + (local->ownership == Ownership::weak ? "@[weak]" : "@[unowned]") + " '" + local->name +
                            "', which retains the object it finds"});
        }
        else if (literal_ != nullptr && !ownedByLiteral(local) && reassigned_.count(local) != 0) {
            note({node, "reads '" + local->name + "', which the code around the block assigns again, so the block would have to retain it"});
        }
    }

    bool ownedByLiteral(const LocalInfo* local) const
    {
        for (const BlockInfo* owner = local->owner; owner != nullptr; owner = owner->parent) {
            if (owner == literal_) {
                return true;
            }
        }
        return false;
    }

    void fieldRead(const Node* node, const FieldInfo* field)
    {
        if (field->threadLocal != nullptr) {
            note({node, "uses @[threadLocal] '" + field->name + "', which each thread makes on first use"});
            return;
        }
        if (!needsCleanup(field->type)) {
            return;
        }
        if (field->ownership != Ownership::strong) {
            note({node, std::string("reads ") + (field->ownership == Ownership::weak ? "@[weak]" : "@[unowned]") + " '" + field->name +
                            "', which retains the object it finds"});
        }
        else if (field->isAtomic) {
            note({node, "reads the @[atomic] reference '" + field->name + "', which retains it"});
        }
    }

    void assignment(const Assignment* node)
    {
        const LocalInfo* local = model_.localOf(node->target);
        if (local != nullptr) {
            if (needsCleanup(local->type) && model_.implicitDeclarations.count(node->id) == 0 && model_.stackOnlyLocals.count(local) == 0) {
                note({node, "assigns '" + local->name + "' again (releasing what it held may free it)"});
            }
            visit(node->value);
            return;
        }
        const FieldInfo* field = model_.fieldOf(node->target);
        if (field == nullptr) {
            auto self = model_.selfFieldRefs.find(node->target->id);
            field = self != model_.selfFieldRefs.end() ? self->second : nullptr;
        }
        if (field != nullptr && field->threadLocal != nullptr) {
            fieldRead(node, field);
        }
        else if (field != nullptr && needsCleanup(field->type)) {
            note({node, "stores into the field '" + field->name + "' (releasing what it held may free it)"});
        }
        if (auto access = nodeCast<FieldAccess>(node->target)) {
            visit(access->receiver);
        }
        else if (node->target->kind != NodeKind::identifier) {
            visit(node->target);
        }
        visit(node->value);
    }

    // A value leaving the function: its receiver owns it, so a reference would need a retain.
    void handOver(const Node* value, const char* what)
    {
        if (value == nullptr) {
            return;
        }
        const Type* type = canonical(model_.typeOf(value));
        if (!needsCleanup(type)) {
            return;
        }
        const Node* bare = stripAttributes(value);
        bool immortal = bare->kind == NodeKind::stringLiteral || bare->kind == NodeKind::nilLiteral ||
                        (isString(type) && model_.constantRefs.count(bare->id) != 0);
        if (!immortal) {
            note({value, what});
        }
    }

    void objectCreation(const Node* node, const ClassInfo* info)
    {
        if (info == nullptr) {
            return;
        }
        if (stackAllocations_.count(node->id) == 0) {
            note({node, "creates a '" + info->name + "' on the heap (it escapes, or is too big for the frame; '@[stack]' on the variable says which)",
                  heapObjectCode});
            return;
        }
        for (const ClassInfo* level = info; level != nullptr; level = level->superclass) {
            for (const FieldInfo& field : level->fields) {
                if (needsCleanup(field.type)) {
                    note({node, "creates a '" + info->name + "' whose field '" + field.name + "' holds a reference, released when the object is destroyed"});
                    return;
                }
                if (field.initializer != nullptr) {
                    visit(field.initializer);
                }
            }
            if (level->initMessage != nullptr) {
                call(node, level->initMessage);
            }
        }
    }

    void call(const Node* site, const MessageInfo* target)
    {
        if (hasBody(target)) {
            summary_.calls.push_back({site, target});
            return;
        }
        if (bodilessMayAllocate(target)) {
            note({site, bodilessReason(target), target->isCopy ? heapObjectCode : (target->accessorField != nullptr ? allocatesCode : unknownTargetCode)});
        }
    }

    std::vector<const MessageInfo*> implementations(const SendInfo& send) const
    {
        std::vector<const MessageInfo*> result;
        const MessageInfo* target = send.target;
        if (target == nullptr) {
            return result;
        }
        if (send.kind != SendKind::vtableCall && send.kind != SendKind::classVtableCall) {
            if (!target->isRequired) {
                result.push_back(target);
            }
            return result;
        }
        for (const auto& message : model_.messages) {
            if (mayRun(send, message.get())) {
                result.push_back(message.get());
            }
        }
        return result;
    }

    static std::vector<const Node*> argumentsOf(const Node* node)
    {
        std::vector<const Node*> arguments;
        if (auto binary = nodeCast<BinarySend>(node)) {
            arguments.push_back(binary->argument);
        }
        else if (auto keyword = nodeCast<KeywordSend>(node)) {
            arguments.assign(keyword->arguments.begin(), keyword->arguments.end());
        }
        return arguments;
    }

    void messageSend(const Node* node, const SendInfo& send)
    {
        const MessageInfo* target = send.target;
        if (target == nullptr) {
            return;
        }
        std::string name = "'" + target->selector + "'";
        if (target->isAsync) {
            note({node, "sends @[async] " + name + ", which makes a task"});
            return;
        }
        std::vector<const MessageInfo*> targets = implementations(send);
        bool unknownRuns = false;
        if (send.kind == SendKind::dynamicSend) {
            if (!target->noalloc) {
                note({node, "sends " + name + " through the protocol '" + (target->owner != nullptr ? target->owner->name : std::string("?")) +
                                "', which doesn't declare it @[noalloc], so its implementations may allocate",
                      unknownTargetCode});
            }
            targets.clear();
            unknownRuns = true;
        }
        else if (mayRunUnseen(send)) {
            if (!target->noalloc) {
                note({node, target->isOpen ? "sends " + name + ", which is @[open] and isn't declared @[noalloc], so another module's override may allocate"
                                           : "copies the object (a new heap object)",
                      unknownTargetCode});
            }
            targets.clear();
            unknownRuns = true;
        }
        else if (targets.empty()) {
            note({node, "calls " + name + ", whose code isn't known here", unknownTargetCode});
            return;
        }
        if (needsCleanup(send.resultType)) {
            note({node, "sends " + name + ", which answers a reference that this code then owns"});
        }
        if (target->failureType != nullptr && needsCleanup(target->failureType)) {
            note({node, "sends " + name + ", which can fail with a reference"});
        }
        for (const MessageInfo* each : targets) {
            call(node, each);
        }
        // Block arguments: pass-through parameters of the callee.
        std::vector<const Node*> arguments = argumentsOf(node);
        for (size_t j = 0; j < arguments.size() && j < target->params.size(); ++j) {
            if (!isBlock(canonical(target->params[j]->type))) {
                continue;
            }
            std::vector<size_t> params;
            bool known = knownBlock(arguments[j], params);
            if (!known && unknownRuns) {
                note({arguments[j], "passes a block that may allocate to " + name + ", which runs it", unknownTargetCode});
                continue;
            }
            if (unknownRuns) {
                for (size_t param : params) {
                    summary_.runs[param] = true;
                }
                continue;
            }
            if (!known) {
                summary_.passed.push_back({arguments[j], targets, j, -1, target->selector});
                continue;
            }
            for (size_t param : params) {
                summary_.passed.push_back({arguments[j], targets, j, static_cast<int>(param), target->selector});
            }
        }
    }

    void sendEffect(const Node* node, const SendInfo& send)
    {
        switch (send.kind) {
        case SendKind::staticCall:
        case SendKind::classStaticCall:
        case SendKind::classVtableCall:
        case SendKind::directMethodCall:
        case SendKind::vtableCall:
        case SendKind::dynamicSend:
        case SendKind::superCall:
        case SendKind::extensionCall:
            messageSend(node, send);
            return;
        case SendKind::newObject:
        case SendKind::constructObject:
            objectCreation(node, send.classInfo);
            return;
        case SendKind::classNew:
            note({node, "creates an object through reflection, on the heap", heapObjectCode});
            return;
        case SendKind::blockInvoke: {
            std::vector<size_t> params;
            if (!knownBlock(sendReceiver(node), params)) {
                note({node, "runs a block whose code isn't known here; take it as a parameter, or give it a @[noalloc] block type",
                      unknownTargetCode});
            }
            for (size_t param : params) {
                summary_.runs[param] = true;
            }
            return;
        }
        case SendKind::cFunctionInvoke:
            note({node, "calls a C function through a pointer, whose effect isn't known", unknownTargetCode});
            return;
        case SendKind::stringConcat:
        case SendKind::stringSplit:
        case SendKind::stringJoin:
        case SendKind::stringFromUtf8:
        case SendKind::stringFromUtf8Lossy:
        case SendKind::stringFromC:
        case SendKind::stringFromChar:
        case SendKind::printString:
            note({node, "makes a string"});
            return;
        case SendKind::stringToUtf8:
        case SendKind::arrayLiteral:
        case SendKind::setLiteral:
        case SendKind::dictionaryKeys:
        case SendKind::dictionaryValues:
        case SendKind::metaFields:
        case SendKind::classFields:
        case SendKind::classMessages:
        case SendKind::classProtocols:
            note({node, "makes a container"});
            return;
        case SendKind::containerAdd:
        case SendKind::containerRemove:
        case SendKind::arrayRemoveLast:
            note({node, "changes the size of a container, which may reallocate it"});
            return;
        case SendKind::arrayDetach:
        case SendKind::arrayReattach:
            note({node, "changes a container, which may copy it"});
            return;
        case SendKind::arraySwap:
            if (isDynamicContainer(canonical(model_.typeOf(sendReceiver(node))))) {
                note({node, "changes a container, which may copy it"});
            }
            return;
        case SendKind::containerAtPut:
        case SendKind::sliceAtPut: {
            const Type* container = canonical(model_.typeOf(sendReceiver(node)));
            if (send.kind == SendKind::containerAtPut && isDynamicContainer(container)) {
                note({node, "stores into a container, which may copy or grow it"});
            }
            else if (container != nullptr && container->inner != nullptr && needsCleanup(container->inner)) {
                note({node, "stores a reference into an element (releasing what it held may free it)"});
            }
            return;
        }
        case SendKind::collectionRange:
        case SendKind::inlineDo: {
            const Type* container = canonical(model_.typeOf(sendReceiver(node)));
            if (container != nullptr && (container->kind == TypeKind::dictionary || container->kind == TypeKind::hashtable ||
                                         (container->kind == TypeKind::set && !isBitSet(container)))) {
                note({node, "walks a dictionary, hashtable or set, which isn't known to be allocation-free"});
            }
            return;
        }
        case SendKind::executorOperation:
            if (send.op == "assume:") {
                return;
            }
            note({node, "sends '" + send.op + "' to the executor '" + send.executor->name + "', which " + (send.op == "stop" ? "runs its 'wakeWith:' block" : "may run any task"),
                  unknownTargetCode});
            return;
        case SendKind::taskOperation: {
            const Type* operand = canonical(send.operandType);
            if (send.op == "nativeHandle") {
                return;
            }
            if (send.op == "duplicateNativeHandle") {
                note({node, "makes a NativeThread"});
                return;
            }
            if (!isInteger(operand) && operand != canonical(model_.types.duration())) {
                note({node, "starts, schedules or waits for a task"});
            }
            return;
        }
        case SendKind::lockOperation:
            if (send.op == "interrupts runDeferred") {
                note({node, "runs deferred work, which may be any @[deferred] message", unknownTargetCode});
            }
            else if (send.op == "semaphore count:") {
                note({node, "makes a Semaphore"});
            }
            return;
        case SendKind::classPerform:
        case SendKind::classGetField:
        case SendKind::classSetField:
        case SendKind::classNamed:
            note({node, "reaches a message or field by name, through reflection", unknownTargetCode});
            return;
        case SendKind::fieldGet:
            if (send.field != nullptr) {
                fieldRead(node, send.field);
            }
            return;
        case SendKind::fieldSet:
            if (send.field != nullptr && needsCleanup(send.field->type)) {
                note({node, "stores into the field '" + send.field->name + "' (releasing what it held may free it)"});
            }
            return;
        default:
            if (needsCleanup(send.resultType) && !inlineResult(send.kind)) {
                note({node, "makes a new '" + typeName(canonical(send.resultType)) + "'"});
            }
            return;
        }
    }

    // Built-in sends whose reference result is a load of something that already exists,
    // retained where it's used (so a borrowed function needn't retain it).
    static bool inlineResult(SendKind kind)
    {
        switch (kind) {
        case SendKind::stringView:
        case SendKind::constant:
        case SendKind::constantValue:
        case SendKind::metaInfo:
        case SendKind::enumName:
        case SendKind::enumQuery:
        case SendKind::enumConstruct:
        case SendKind::containerAt:
        case SendKind::containerAtIfAbsent:
        case SendKind::arrayFirst:
        case SendKind::arrayLast:
        case SendKind::sliceAt:
        case SendKind::pointerLoad:
        case SendKind::fixedArrayLiteral:
        case SendKind::tupleLiteral:
        case SendKind::inlineIf:
        case SendKind::inlineIfNil:
        case SendKind::optionalOr:
        case SendKind::inlineToDo:
        case SendKind::inlineTimesRepeat:
        case SendKind::inlineDo:
        case SendKind::inlineEnumDo:
        case SendKind::failureHandler:
        case SendKind::interval:
        case SendKind::collectionRange:
        case SendKind::enumRange:
        case SendKind::lockOperation:
            return true;
        default:
            return false;
        }
    }

    // ---- spreading

    void spreadRuns()
    {
        auto runs = [&](const MessageInfo* target, size_t index) {
            auto found = summaries_.find(target);
            if (found != summaries_.end()) {
                return index < found->second.runs.size() && found->second.runs[index];
            }
            // Trusted code may run any block it's given.
            return true;
        };
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& [message, summary] : summaries_) {
                for (const PassedBlock& passed : summary.passed) {
                    if (passed.param < 0 || summary.runs[static_cast<size_t>(passed.param)]) {
                        continue;
                    }
                    for (const MessageInfo* target : passed.targets) {
                        if (runs(target, passed.argument)) {
                            summary.runs[static_cast<size_t>(passed.param)] = true;
                            changed = true;
                            break;
                        }
                    }
                }
            }
        }
        runs_ = runs;
    }

    void resolvePassed(Summary& summary)
    {
        for (const PassedBlock& passed : summary.passed) {
            if (passed.param >= 0 || summary.own) {
                continue;
            }
            for (const MessageInfo* target : passed.targets) {
                if (runs_(target, passed.argument)) {
                    summary.own = Reason{passed.site, "passes a block that may allocate to '" + passed.selector + "', which runs it", unknownTargetCode};
                    break;
                }
            }
        }
    }

    // A function's reason: its own, or the first call of something that may allocate.
    bool spread(Summary& summary, std::optional<Reason>& reason)
    {
        if (reason) {
            return false;
        }
        if (summary.own) {
            reason = summary.own;
            return true;
        }
        for (const auto& [site, target] : summary.calls) {
            if (reasons_.count(target) != 0) {
                reason = Reason{site, "", allocatesCode, target};
                return true;
            }
        }
        return false;
    }

    void spreadEffects()
    {
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& message : model_.messages) {
                auto found = summaries_.find(message.get());
                if (found == summaries_.end() || reasons_.count(message.get()) != 0) {
                    continue;
                }
                std::optional<Reason> reason;
                if (spread(found->second, reason)) {
                    reasons_[message.get()] = *reason;
                    changed = true;
                }
            }
        }
        for (LiteralJob& job : literals_) {
            std::optional<Reason> reason;
            spread(job.summary, reason);
            literalReasons_.push_back(reason);
        }
    }

    // "a → b what", following calls from `reason` to where the allocation is; `last` is that reason, or the call that
    // leads into bob's core.
    std::string chain(const std::string& start, const Reason& reason, const Reason*& last) const
    {
        std::string text = start;
        const Reason* at = &reason;
        const Reason* intoCore = nullptr;
        std::unordered_set<const MessageInfo*> seen;
        while (at->via != nullptr && seen.insert(at->via).second) {
            if (intoCore == nullptr) {
                text += (text.empty() ? "" : " → ") + at->via->selector;
                intoCore = model_.isFromCore(at->via->origin) ? at : nullptr;
            }
            auto next = reasons_.find(at->via);
            if (next == reasons_.end()) {
                break;
            }
            at = &next->second;
        }
        last = intoCore != nullptr ? intoCore : at;
        return text + (text.empty() ? "" : " ") + at->what;
    }

    // ---- results

    void record()
    {
        for (auto& [message, summary] : summaries_) {
            auto* writable = const_cast<MessageInfo*>(message);
            writable->runsBlockParam = summary.runs;
            auto reason = reasons_.find(message);
            writable->mayAllocate = reason != reasons_.end();
            if (writable->mayAllocate) {
                const Reason* last = nullptr;
                writable->allocationReason = chain(message->selector, reason->second, last);
            }
        }
        for (const auto& message : model_.messages) {
            if (hasBody(message.get()) || message->compileTimeOnly) {
                continue;
            }
            message->mayAllocate = !message->isRequired && bodilessMayAllocate(message.get());
            for (const LocalInfo* param : message->params) {
                message->runsBlockParam.push_back(isBlock(canonical(param->type)));
            }
        }
    }

    void report()
    {
        for (const auto& each : model_.messages) {
            const MessageInfo* message = each.get();
            auto found = reasons_.find(message);
            if (found == reasons_.end() || !message->noalloc || reported_.count(message) != 0) {
                continue;
            }
            const Reason& reason = found->second;
            // A @[noalloc] callee reports the same allocation itself.
            if (reason.via != nullptr && reason.via->noalloc && hasBody(reason.via)) {
                continue;
            }
            const Reason* last = nullptr;
            std::string text = chain(message->selector, reason, last);
            if (message->isInterrupt) {
                diagnostics_.error(last->site->range, "sema.interruptUnsafe",
                                   "interrupt handler '" + message->selector +
                                       "' must not allocate or touch reference counting (an interrupt can arrive in the middle of either): " + text);
            }
            else if (message->owner == nullptr && message->extension == nullptr && isPlatformHook(message)) {
                diagnostics_.error(last->site->range, "sema.platformUnsafe",
                                   "Platform hook '" + message->selector +
                                       "' must not allocate or touch reference counting (the runtime calls it from inside its allocator and its traps): " + text);
            }
            else {
                diagnostics_.error(last->site->range, last->code, "'" + displayName(message) + "' is @[noalloc] but may allocate: " + text);
            }
            failed_.insert(message);
        }
        for (const auto& message : model_.messages) {
            if (message->noalloc && message->accessorField != nullptr && message->mayAllocate) {
                diagnostics_.error(message->owner->decl->nameRange, allocatesCode,
                                   "'" + displayName(message.get()) + "' is @[noalloc] but may allocate: " + message->allocationReason +
                                       "; write the message, or make the field plain data");
            }
        }
        for (size_t i = 0; i < literals_.size(); ++i) {
            if (!literalReasons_[i]) {
                continue;
            }
            const Reason& reason = *literalReasons_[i];
            if (reason.via != nullptr && reason.via->noalloc && hasBody(reason.via)) {
                continue;
            }
            const Reason* last = nullptr;
            std::string text = chain("", reason, last);
            diagnostics_.error(last->site->range, last->code, "this block is @[noalloc] but may allocate: " + text);
        }
    }

    bool isPlatformHook(const MessageInfo* message) const
    {
        for (const MessageInfo* hook : model_.platform.messages) {
            if (hook == message) {
                return true;
            }
        }
        return false;
    }

    void borrow()
    {
        auto clean = [](const Summary& summary, bool allocates) {
            if (allocates) {
                return false;
            }
            for (bool runs : summary.runs) {
                if (runs) {
                    return false;
                }
            }
            return true;
        };
        for (const auto& [message, summary] : summaries_) {
            if (failed_.count(message) != 0 || !clean(summary, reasons_.count(message) != 0)) {
                continue;
            }
            model_.borrowedMessages.insert(message);
            model_.borrowedBlocks.insert(summary.blocks.begin(), summary.blocks.end());
        }
        for (size_t i = 0; i < literals_.size(); ++i) {
            if (!literalReasons_[i]) {
                model_.borrowedBlocks.insert(literals_[i].info);
                model_.borrowedBlocks.insert(literals_[i].summary.blocks.begin(), literals_[i].summary.blocks.end());
            }
        }
    }

    SemanticModel& model_;
    DiagnosticEngine& diagnostics_;
    const std::unordered_set<const MessageInfo*>& reported_;
    std::unordered_set<NodeId> stackAllocations_;
    std::unordered_map<const MessageInfo*, Summary> summaries_;
    std::vector<LiteralJob> literals_;
    std::unordered_map<const MessageInfo*, Reason> reasons_;
    std::vector<std::optional<Reason>> literalReasons_;
    std::unordered_set<const MessageInfo*> failed_;
    std::function<bool(const MessageInfo*, size_t)> runs_;

    // The function being summarized.
    const MessageInfo* message_ = nullptr;
    const BlockInfo* literal_ = nullptr;
    Summary summary_;
    std::unordered_map<const LocalInfo*, std::vector<const Node*>> definitions_;
    std::unordered_set<const LocalInfo*> reassigned_;
};

}

void analyzeEffects(SemanticModel& model, DiagnosticEngine& diagnostics, const std::unordered_set<const MessageInfo*>& reported)
{
    Effects(model, diagnostics, reported).run();
}

}

namespace bob::sema {

std::string allocationReasonOf(const MessageInfo& message)
{
    return message.mayAllocate && message.allocationReason.empty() ? detail::bodilessReason(&message) : message.allocationReason;
}

}
