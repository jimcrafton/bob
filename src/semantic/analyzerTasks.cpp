// Tasks and durations (design §10.4, stage 1): `{ … } start` runs a block on
// another thread and answers a `Task of: R`; `t wait`, `t wait: d`,
// `t wait: d ifTimedOut: { … }` and `t isDone`; `n milliseconds` and friends
// make a `Duration`. A started block copies what it captures and may not change
// it, and everything it captures or answers must be shareable.

#include "abi.h"
#include "analyzerInternal.h"

#include <algorithm>
#include <functional>

namespace bob::sema::detail {

namespace {

struct DurationUnit {
    const char* selector;
    int64_t nanoseconds;
};

const DurationUnit durationUnits[] = {
    {"nanoseconds", 1},
    {"microseconds", 1000},
    {"milliseconds", 1000000},
    {"seconds", 1000000000},
};

}

std::string Analyzer::notShareable(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return "";
    }
    switch (type->kind) {
    case TypeKind::classType: {
        const ClassInfo* info = type->classInfo;
        if (info != nullptr && (info->isShareable || info->isSynchronized || info == model_.nativeThreadClass)) {
            return "";
        }
        const FieldInfo* plain = nullptr;
        bool locked = false;
        if (info != nullptr && !info->isProtocol) {
            for (const FieldInfo& field : info->fields) {
                if (field.isHidden) {
                    continue;
                }
                if (field.isAtomic || field.isMutex || field.isSpinLock) {
                    locked = true;
                }
                else if (plain == nullptr) {
                    plain = &field;
                }
            }
        }
        if (locked && plain != nullptr) {
            return "it's an object, and its field '" + plain->name +
                   "' could be changed by another task at the same time (a class is shared when every field is @[atomic] or @[mutex])";
        }
        return "it's an object, and another task could change it at the same time (unless its class is @[shareable], or every field of it is "
               "@[atomic] or @[mutex])";
    }
    case TypeKind::block:
    case TypeKind::blockToInfer:
        return "a block can reach variables another task could change";
    case TypeKind::pointer:
    case TypeKind::slice:
        return "it points at memory another task could change";
    case TypeKind::taskGroup:
        return "a group belongs to its 'Tasks run:' block; give the task its own 'Tasks run:' for nested work";
    case TypeKind::optional:
        return type->inner != nullptr ? notShareable(type->inner) : "";
    case TypeKind::array:
    case TypeKind::set:
    case TypeKind::dictionary:
    case TypeKind::fixedArray: {
        std::string why = type->inner != nullptr ? notShareable(type->inner) : "";
        return why.empty() ? "" : "its elements can't be shared: " + why;
    }
    case TypeKind::hashtable: {
        std::string key = type->key != nullptr ? notShareable(type->key) : "";
        if (!key.empty()) {
            return "its keys can't be shared: " + key;
        }
        std::string value = notShareable(type->inner);
        return value.empty() ? "" : "its values can't be shared: " + value;
    }
    case TypeKind::record:
        for (const FieldInfo& field : type->record->fields) {
            std::string why = notShareable(field.type);
            if (!why.empty()) {
                return std::string(type->record->isTuple ? "its element '" : "its field '") + field.name + "' can't be shared: " + why;
            }
        }
        return "";
    case TypeKind::payloadEnum:
        for (const EnumMemberInfo& member : type->enumInfo->members) {
            std::string why = member.payload != nullptr ? notShareable(member.payload) : "";
            if (!why.empty()) {
                return "its member '" + member.name + "' can't be shared: " + why;
            }
        }
        return "";
    default:
        return "";
    }
}

// What the block captures is copied into it when it starts (the environment of
// a started block holds values, never variables), so assigning or changing a
// captured variable inside it would only change the copy: that's an error.
void Analyzer::checkStartedBlock(const BlockLiteral* literal, const BlockInfo* info)
{
    for (const LocalInfo* captured : info->captures) {
        std::string why = notShareable(captured->type);
        if (!why.empty()) {
            error(literal, "sema.notShareable",
                  "a started block can't use '" + captured->name + "' (a '" + typeName(captured->type) + "'): " + why +
                      "; pass the values it needs instead");
        }
    }
    auto isCaptured = [&](const LocalInfo* local) {
        return local != nullptr && std::find(info->captures.begin(), info->captures.end(), local) != info->captures.end();
    };
    std::function<void(const Node*)> walk = [&](const Node* node) {
        if (node == nullptr) {
            return;
        }
        if (auto assignment = nodeCast<Assignment>(node)) {
            const LocalInfo* target = rootLocal(assignment->target);
            if (isCaptured(target)) {
                error(assignment->target, "sema.startedBlockAssigns",
                      "a started block works on its own copy of '" + target->name +
                          "', so it can't change it; answer the new value from the block and read it with 'wait'");
            }
        }
        // The block runs on another thread, outside the turn of a shareable `self`.
        auto selfField = model_.selfFieldRefs.find(node->id);
        auto access = nodeCast<FieldAccess>(node);
        const FieldInfo* directField = selfField != model_.selfFieldRefs.end() ? selfField->second
                                       : access != nullptr && access->receiver->kind == NodeKind::selfExpr ? model_.fieldOf(node)
                                                                                                           : nullptr;
        if (directField != nullptr && directField->owner != nullptr && directField->owner->isShareable) {
            error(node, "sema.shareableField",
                  "a started block runs outside the turn of @[shareable] '" + directField->owner->name + "', so it can't use the field '" +
                      directField->name + "' directly; send 'self' a message instead");
        }
        auto send = model_.sends.find(node->id);
        if (send != model_.sends.end() && send->second.classInfo != nullptr && send->second.classInfo->isShareable && !send->second.takesTurn) {
            send->second.takesTurn = true;
        }
        if (send != model_.sends.end() && send->second.kind == SendKind::fieldSet && send->second.field != nullptr &&
            send->second.field->owner != nullptr && send->second.field->owner->isShareable) {
            error(node, "sema.readOnlyField",
                  "a started block runs outside the turn of @[shareable] '" + send->second.field->owner->name +
                      "', so it can't change '" + send->second.field->name + "'; send 'self' a message that does");
        }
        if (auto unary = nodeCast<UnarySend>(node); unary != nullptr && model_.writeBacks.count(node->id) != 0) {
            const Type* holder = canonical(model_.typeOf(unary->receiver));
            if (isClass(holder) && holder->classInfo->isShareable) {
                error(node, "sema.readOnlyField",
                      "a started block runs outside the turn of @[shareable] '" + holder->classInfo->name + "', so it can't change '" +
                          unary->selector + "'; send 'self' a message that does");
            }
        }
        if (send != model_.sends.end() && changesReceiver(send->second)) {
            const Node* receiver = sendReceiver(node);
            const LocalInfo* target = rootLocal(model_.changedPlace(receiver));
            if (isCaptured(target)) {
                error(receiver, "sema.startedBlockAssigns",
                      "a started block works on its own copy of '" + target->name +
                          "', so it can't change it; build the new value inside the block and answer it");
            }
        }
        for (const ChildRef& child : childrenOf(node)) {
            walk(child.node);
        }
    };
    for (const Node* statement : literal->statements) {
        walk(statement);
    }
}

void Analyzer::ensureThreadType(const std::string& name, const Node* where)
{
    if (name != "ThreadOptions" && name != "ThreadPriority" && name != "ComApartment" && name != "NativeThread") {
        return;
    }
    if (Declaration declared = lookupName(name); declared && declared.constant == nullptr) {
        return;
    }
    if (options_.freestanding) {
        error(where, "sema.platformHosted", "'" + name + "' needs an operating system's threads; a freestanding program has none");
    }
    if (name == "NativeThread") {
        makeNativeThread();
        return;
    }
    makeThreadOptions();
}

void Analyzer::makeNativeThread()
{
    if (model_.nativeThreadClass != nullptr) {
        return;
    }
    model_.nativeThreadClass = synthesizeMetaClass("NativeThread", {{"handle", types_.integer(64, false)}});
    model_.nativeThreadClass->fields[0].isPublic = false;
    model_.nativeThreadClass->reflectLevel = ReflectLevel::none;
}

const Type* Analyzer::checkNativeHandle(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    const Type* type = canonical(receiver);
    const bool owned = model_.nativeThreadClass != nullptr && type == model_.nativeThreadClass->type;
    const bool current = receiver == types_.threadId();
    const bool duplicates = selector == "duplicateNativeHandle";
    if ((selector != "nativeHandle" && !duplicates) || (!owned && !current && !isTask(type)) || (owned && duplicates)) {
        return nullptr;
    }
    if (current) {
        auto asked = nodeCast<UnarySend>(send->receiver);
        const SendInfo* info = asked != nullptr ? model_.sendOf(asked) : nullptr;
        if (info == nullptr || info->operandType == nullptr || info->operandType->instance != types_.thread()) {
            error(send->selectorRange, "sema.invalidThread",
                  "a ThreadId only identifies a thread; '" + selector + "' is for the running one, written 'Thread current " + selector + "'");
            return types_.error();
        }
    }
    if (options_.freestanding) {
        error(send->selectorRange, "sema.platformHosted", "'" + selector + "' needs an operating system's threads; a freestanding program has none");
    }
    if (context_.compileTime && !current) {
        error(send->selectorRange, "sema.invalidThread", "compile-time code runs inside the compiler, on no thread of the program");
    }
    if (duplicates) {
        makeNativeThread();
        addSend(send, SendKind::taskOperation, selector, receiver, model_.nativeThreadClass->type);
        return model_.nativeThreadClass->type;
    }
    requireUnsafe(send, "'nativeHandle'", owned    ? "answers a handle that's closed with the 'NativeThread'"
                                          : current ? "answers a handle that's closed when the thread ends"
                                                    : "answers a handle that's closed with the task");
    addSend(send, SendKind::taskOperation, selector, receiver, types_.integer(64, false));
    return types_.integer(64, false);
}

void Analyzer::makeThreadOptions()
{
    if (model_.threadOptionsClass != nullptr) {
        return;
    }
    model_.threadPriorityEnum = builtinEnum("ThreadPriority", abi::threadPriorityNames, std::size(abi::threadPriorityNames));
    model_.comApartmentEnum = builtinEnum("ComApartment", abi::comApartmentNames, std::size(abi::comApartmentNames));
    model_.threadOptionsClass = synthesizeMetaClass("ThreadOptions", {{"name", types_.string()},
                                                                     {"stackSize", types_.int64()},
                                                                     {"priority", types_.optionalOf(model_.threadPriorityEnum->type)},
                                                                     {"processors", types_.arrayOf(types_.int64())},
                                                                     {"apartment", types_.optionalOf(model_.comApartmentEnum->type)}});
    model_.threadOptionsClass->reflectLevel = ReflectLevel::none;
}

// The argument of `startOnNewThread:` and `start:onNewThread:`.
void Analyzer::checkThreadOptions(const Node* argument, const std::string& selector)
{
    makeThreadOptions();
    checkArgument(argument, model_.threadOptionsClass->type);
    if (options_.freestanding) {
        error(argument, "sema.platformHosted", "'" + selector + "' needs an operating system's threads; a freestanding program has none");
    }
    if (context_.compileTime) {
        error(argument, "sema.invalidThread", "compile-time code runs inside the compiler, so it can't choose how a thread runs");
    }
}

const Type* Analyzer::checkTaskUnary(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    const Type* type = canonical(receiver);
    if (const Type* handle = checkNativeHandle(send, receiver)) {
        return handle;
    }
    if (model_.nativeThreadClass != nullptr && type == model_.nativeThreadClass->type) {
        error(send->selectorRange, "sema.unknownMessage", "'NativeThread' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        return types_.error();
    }
    if (isInteger(type) && type->distinctOf == nullptr && receiver != types_.duration()) {
        for (const DurationUnit& unit : durationUnits) {
            if (selector == unit.selector) {
                addSend(send, SendKind::taskOperation, selector, receiver, types_.duration());
                return types_.duration();
            }
        }
        return nullptr;
    }
    if (receiver->kind == TypeKind::meta && receiver->instance == types_.thread()) {
        if (selector != "current") {
            error(send->selectorRange, "sema.unknownMessage", "'Thread' doesn't understand '" + selector + "'; it understands " + understoodMessages(receiver));
            return types_.error();
        }
        if (context_.compileTime) {
            error(send, "sema.invalidThread", "compile-time code runs inside the compiler, on no thread of the program");
        }
        addSend(send, SendKind::ioOperation, selector, receiver, types_.threadId());
        return types_.threadId();
    }
    if (receiver == types_.duration()) {
        if (selector == "asNanoseconds") {
            addSend(send, SendKind::taskOperation, selector, receiver, types_.int64());
            return types_.int64();
        }
        return nullptr;
    }
    if (isBlock(type) && (selector == "start" || selector == "startOnNewThread")) {
        const Type* task = checkStartedLiteral(send->receiver, type, selector.c_str(), "{ self crunch: chunk } start");
        if (task != types_.error()) {
            addSend(send, SendKind::taskOperation, selector, receiver, task);
        }
        return task;
    }
    if (type->kind == TypeKind::taskGroup || (type->kind == TypeKind::meta && type->instance == types_.taskGroup())) {
        error(send->selectorRange, "sema.unknownMessage",
              (type->kind == TypeKind::meta ? "'Tasks' understands " : "a task group understands ") + understoodMessages(type));
        return types_.error();
    }
    if (type->kind == TypeKind::meta && type->instance == types_.taskPool()) {
        error(send->selectorRange, "sema.unknownMessage", "'TaskPool' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        return types_.error();
    }
    if (isTaskPool(type)) {
        error(send->selectorRange, "sema.unknownMessage", "a TaskPool doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        return types_.error();
    }
    if (!isTask(type)) {
        return nullptr;
    }
    if (selector == "wait") {
        checkWaitOnOwnQueue(send->receiver);
        addSend(send, SendKind::taskOperation, selector, type, type->inner);
        if (type->key != nullptr) {
            noteFailure(send, selector, type->key);
        }
        return type->inner;
    }
    if (selector == "isDone") {
        addSend(send, SendKind::taskOperation, selector, type, types_.boolType());
        return types_.boolType();
    }
    error(send->selectorRange, "sema.unknownMessage", "a Task doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
    return types_.error();
}

const Type* Analyzer::checkStartedLiteral(const Node* blockNode, const Type* blockType, const char* selector, const char* example)
{
    auto literal = nodeCast<BlockLiteral>(blockNode);
    if (literal == nullptr || !literal->params.empty()) {
        error(blockNode, "sema.startNeedsBlock",
              std::string("'") + selector + "' needs a block literal without parameters, such as '" + example +
                  "', so the compiler can check what it uses");
        return types_.error();
    }
    const BlockInfo* info = model_.blockOf(literal);
    const Type* result = blockType->result != nullptr ? canonical(blockType->result) : types_.voidType();
    std::string why = notShareable(result);
    if (!why.empty()) {
        error(blockNode, "sema.notShareable", "a started block can't answer a '" + typeName(result) + "': " + why);
    }
    if (info != nullptr) {
        model_.startedBlocks.insert(info);
        checkStartedBlock(literal, info);
    }
    return types_.taskOf(result);
}

void Analyzer::applyAsync(MessageInfo* message, const MessageDecl* decl)
{
    if (!hasAttribute(decl, "async")) {
        return;
    }
    const char* problem = nullptr;
    if (message->isMain) {
        problem = "'main' is the program itself; it can't run as a task";
    }
    else if (message->compileTimeOnly) {
        problem = "compile-time code runs inside the compiler, not on threads";
    }
    else if (message->externC) {
        problem = "a C function is called synchronously by C";
    }
    else if (message->isInterrupt) {
        problem = "an interrupt handler runs when the CPU enters it";
    }
    else if (unitProgram_ == &model_.platform) {
        problem = "a Platform hook is called by the runtime";
    }
    if (problem != nullptr) {
        error(decl->selectorRange, "sema.invalidAsync", std::string("'") + message->selector + "' can't be @[async]: " + problem);
        return;
    }
    if (message->isInstance && message->owner != nullptr && !message->owner->isShareable && !message->owner->isSynchronized) {
        error(decl->selectorRange, "sema.invalidAsync",
              "an @[async] instance message would let another task use 'self' (a '" + message->owner->name +
                  "') while this one does; make the class @[shareable], or make the message @[static] and pass the values it needs");
        return;
    }    bool shareable = true;
    auto require = [&](const Type* type, const std::string& what) {
        std::string why = notShareable(type);
        if (!why.empty()) {
            error(decl->selectorRange, "sema.notShareable",
                  "@[async] '" + message->selector + "' runs on another task, so " + what + " can't be a '" + typeName(type) + "': " + why);
            shareable = false;
        }
    };
    if (message->self != nullptr) {
        require(message->self->type, "its receiver");
    }
    for (const LocalInfo* param : message->params) {
        require(param->type, "the parameter '" + param->name + "'");
    }
    require(message->returnType, "its result");
    message->isAsync = shareable;
}

void Analyzer::checkShareableClass(ClassInfo* info)
{
    auto require = [&](SourceRange where, const MessageInfo* message, const Type* type, const std::string& what) {
        std::string why = notShareable(type);
        if (!why.empty()) {
            error(where, "sema.notShareable",
                  "'" + message->selector + "' is a public message of @[shareable] '" + info->name + "', so other tasks send it; " + what +
                      " can't be a '" + typeName(type) + "': " + why + ". Make the message private if only 'self' sends it");
        }
    };
    for (const MessageInfo* message : info->methodList) {
        if (message->isCopy || message->isInit || message->isPrivate || message->decl == nullptr) {
            continue;
        }
        // A protocol default's sends to self go through the protocol, from outside the turn.
        if (message->owner != info) {
            error(info->decl->nameRange, "sema.shareableDefault",
                  "@[shareable] '" + info->name + "' must define '" + message->selector + "' itself instead of adopting '" + message->owner->name +
                      "''s default, which sends to self through the protocol");
            continue;
        }
        for (const LocalInfo* param : message->params) {
            require(message->decl->selectorRange, message, param->type, "the parameter '" + param->name + "'");
        }
        require(message->decl->selectorRange, message, message->returnType, "its result");
    }
    for (const FieldInfo& field : info->fields) {
        if (field.owner != info || !field.isPublic || field.decl == nullptr) {
            continue;
        }
        std::string why = notShareable(field.type);
        if (!why.empty()) {
            error(field.decl->nameRange, "sema.notShareable",
                  "'" + field.name + "' is a public field of @[shareable] '" + info->name + "', so other tasks read it; it can't be a '" +
                      typeName(field.type) + "': " + why + ". Make it private");
        }
    }
}

const FieldInfo* Analyzer::unshareableField(const ClassInfo* info)
{
    for (const FieldInfo& field : info->fields) {
        if (!notShareable(field.type).empty()) {
            return &field;
        }
    }
    return nullptr;
}

void Analyzer::checkShareableCopy(SourceRange where, const ClassInfo* info)
{
    const FieldInfo* field = unshareableField(info);
    if (field == nullptr) {
        return;
    }
    error(where, "sema.shareableCopy",
          "@[shareable] '" + info->name + "' can't be copied: its field '" + field->name + "' (a '" + typeName(field->type) +
              "') isn't shareable, and a copy would share it with the original, so tasks inside each could change it at once; "
              "give the field a shareable type, or build the new object and send it what it needs");
}

bool Analyzer::insideShareable(const Node* receiverNode, const ClassInfo* info) const
{
    if (receiverNode == nullptr || (receiverNode->kind != NodeKind::selfExpr && receiverNode->kind != NodeKind::superExpr)) {
        return false;
    }
    const MessageInfo* message = context_.message;
    if (message == nullptr || !message->isInstance) {
        return false;
    }
    if (message->owner != nullptr) {
        return message->owner->isKindOf(info);
    }
    return message->extension != nullptr && info->extensionsInside;
}

// A bare field name in an extension of an imported @[shareable] class that isn't
// `extensionsInside`: the extension runs outside the object's turn.
void Analyzer::checkOutsideFieldName(const Node* name, const FieldInfo* field)
{
    const MessageInfo* message = context_.message;
    if (field->owner == nullptr || !field->owner->isShareable || message == nullptr || message->extension == nullptr ||
        field->owner->extensionsInside) {
        return;
    }
    error(name, "sema.shareableField",
          "an extension of @[shareable] '" + field->owner->name + "' runs outside its turn, so it reaches '" + field->name + "' only as 'self " +
              field->name + "', which takes the turn (and can't change it)");
}

bool Analyzer::isOwnQueueTask(const Node* taskNode) const
{
    while (auto attributed = nodeCast<AttributedExpr>(taskNode)) {
        taskNode = attributed->expression;
    }
    if (const LocalInfo* local = model_.localOf(taskNode)) {
        return ownQueueTasks_.count(local) != 0;
    }
    const SendInfo* send = model_.sendOf(taskNode);
    if (send == nullptr) {
        return false;
    }
    const Node* receiver = nullptr;
    if (auto unary = nodeCast<UnarySend>(taskNode)) {
        receiver = unary->receiver;
    }
    else if (auto keyword = nodeCast<KeywordSend>(taskNode)) {
        receiver = keyword->receiver;
    }
    return send->target != nullptr && send->target->isAsync && send->target->isInstance && send->classInfo != nullptr &&
           send->classInfo->isShareable && insideShareable(receiver, send->classInfo);
}

void Analyzer::checkWaitOnOwnQueue(const Node* taskNode)
{
    if (isOwnQueueTask(taskNode)) {
        error(taskNode, "sema.waitOnOwnQueue",
              "this task is queued behind the message that's waiting for it, on the same object, so it could never start; "
              "answer the Task instead of waiting, or send a plain (not @[async]) message");
    }
}

const Type* Analyzer::sentType(const Node* site, const MessageInfo* target, const Type* receiver)
{
    const Type* answer = target->returnType;
    if (isSelfType(answer)) {
        const Type* self = receiver != nullptr ? receiver : target->owner->type;
        answer = answer->kind == TypeKind::optional ? types_.optionalOf(self) : self;
    }
    if (!target->isAsync) {
        return answer;
    }
    if (asyncMarks_.count(site) != 0) {
        asyncMarksUsed_.insert(site);
    }
    else if (!importing() && asyncReported_.insert(site).second) {
        std::vector<FixIt> fixes{FixIt{{site->range.begin, site->range.begin}, "async "}};
        if (receivers_.count(site) != 0 && !site->parenthesized) {
            fixes = {FixIt{{site->range.begin, site->range.begin}, "(async "}, FixIt{{site->range.end, site->range.end}, ")"}};
        }
        diagnostics_.error(site->range, "sema.asyncUnmarked",
                           "'" + target->selector + "' is @[async]: sending it starts a task and answers a Task, so the send is marked "
                           "with 'async' in front, as in 'async account withdraw: 20'",
                           fixes);
    }
    if (context_.compileTime) {
        error(site, "sema.invalidAsync", "compile-time code can't start tasks; '" + target->selector + "' is @[async]");
    }
    return types_.taskOf(canonical(answer));
}

// `async send` (design §10.4 decision 2): the mark belongs on a send of an @[async]
// message, and only there.
const Type* Analyzer::checkAsyncMark(const AttributedExpr* mark, const Type* expected)
{
    const Node* send = mark->expression;
    if (auto clause = nodeCast<KeywordSend>(send); clause != nullptr && clause->failureHandler) {
        send = clause->receiver;
    }
    asyncMarks_.insert(send);
    const Type* type = check(mark->expression, expected);
    asyncMarks_.erase(send);
    if (asyncMarksUsed_.erase(send) != 0 || type == types_.error() || !asyncReported_.insert(mark).second) {
        return type;
    }
    const SendInfo* info = model_.sendOf(send);
    std::string what = info != nullptr && info->target != nullptr ? "'" + info->target->selector + "' isn't @[async], so this send runs now"
                                                                   : "this isn't a send of an @[async] message";
    diagnostics_.error({mark->range.begin, mark->range.begin + 5}, "sema.asyncMark",
                       "'async' marks a send that starts a task; " + what + " (to start other work, use '{ … } start')",
                       {FixIt{{mark->range.begin, send->range.begin}, ""}});
    return type;
}

// The block runs in place with a fresh group; `group start: { … }` starts a task
// in it, and the group waits for all of them when the block is left, however
// it's left (the end or `return`).
const Type* Analyzer::checkTasksRun(const KeywordSend* send, const Type* expected)
{
    bool used = statementExpression_ != send;
    auto literal = nodeCast<BlockLiteral>(send->arguments[0]);
    if (literal == nullptr || literal->params.size() != 1) {
        check(send->arguments[0], nullptr);
        error(send->arguments[0], "sema.inlinedNeedsBlock",
              "'Tasks run:' needs a block literal with one parameter, the group: 'Tasks run: { [group] group start: { … }; }'");
        return types_.error();
    }
    auto param = static_cast<const BlockParam*>(literal->params[0]);
    if (param->type != nullptr && resolveType(param->type) != types_.taskGroup()) {
        error(param, "sema.typeMismatch", "the parameter of 'Tasks run:' is the task group, a 'Tasks'");
    }
    BlockInfo* info = newBlockInfo(literal, true);
    pushScope(literal);
    LocalInfo* group = declareLocal(param->name, types_.taskGroup(), param, param->range);
    group->readOnly = true;
    info->params.push_back(group);
    model_.localRefs[param->id] = group;
    taskGroupHomes_[group] = context_.block;
    keyScope(&literal->statements);
    const Type* value = checkInlinedBlock(literal, nullptr, used, expected, {literal, send, InlinedKind::other, false, false, nullptr});
    popScope();
    remember(literal, value);
    if (send->arguments.size() == 2) {
        checkArgument(send->arguments[1], types_.taskPool());
    }
    addSend(send, SendKind::taskOperation, send->selector, types_.taskGroup(), value);
    return value;
}

// `pool start: { … }` and `group start: { … } on: pool`: the same rules as `start`.
const Type* Analyzer::checkStartIn(const KeywordSend* send, const std::string& op, const char* example)
{
    const Type* block = check(send->arguments[0], nullptr);
    if (op == "start:onNewThread:") {
        checkThreadOptions(send->arguments[1], op);
    }
    else if (send->arguments.size() == 2) {
        checkArgument(send->arguments[1], types_.taskPool());
    }
    if (block == types_.error()) {
        return types_.error();
    }
    if (!isBlock(block)) {
        error(send->arguments[0], "sema.startNeedsBlock", std::string("'") + send->selector + "' needs a block literal without parameters, such as '" +
                                                              example + "'");
        return types_.error();
    }
    const Type* task = checkStartedLiteral(send->arguments[0], canonical(block), send->selector.c_str(), example);
    if (task != types_.error()) {
        addSend(send, SendKind::taskOperation, op, canonical(block), task);
    }
    return task;
}

const Type* Analyzer::checkTaskKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    const Type* type = canonical(receiver);
    const std::string& selector = send->selector;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    auto unknown = [&](const std::string& message) {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage", message);
        return types_.error();
    };
    if (isBlock(type) && selector == "startOnNewThread:") {
        const Type* task = checkStartedLiteral(send->receiver, type, selector.c_str(), "{ self renderLoop; } startOnNewThread: options");
        checkThreadOptions(send->arguments[0], selector);
        if (task != types_.error()) {
            addSend(send, SendKind::taskOperation, selector, receiver, task);
        }
        return task;
    }
    if (type->kind == TypeKind::meta && type->instance == types_.taskGroup()) {
        if (selector == "run:" || selector == "run:on:") {
            return checkTasksRun(send, expected);
        }
        return unknown("'Tasks' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
    }
    if (type->kind == TypeKind::meta && type->instance == types_.thread()) {
        return unknown("'Thread' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
    }
    if (type->kind == TypeKind::meta && type->instance == types_.taskPool()) {
        if (selector != "threads:") {
            return unknown("'TaskPool' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        }
        checkArgument(send->arguments[0], types_.int64());
        addSend(send, SendKind::taskOperation, selector, types_.int64(), types_.taskPool());
        return types_.taskPool();
    }
    if (isTaskPool(type)) {
        if (selector != "start:") {
            return unknown("a TaskPool doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        }
        return checkStartIn(send, "pool start:", "pool start: { self crunch: chunk }");
    }
    if (type->kind == TypeKind::taskGroup) {
        if (selector != "start:" && selector != "start:on:" && selector != "start:onNewThread:") {
            return unknown("a task group doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        }
        const LocalInfo* group = model_.localOf(send->receiver);
        auto home = group != nullptr ? taskGroupHomes_.find(group) : taskGroupHomes_.end();
        if (home == taskGroupHomes_.end() || home->second != context_.block) {
            for (const Node* argument : send->arguments) {
                check(argument, nullptr);
            }
            error(send->receiver, "sema.groupOutsideRun",
                  "'" + selector + "' must be sent to the group directly inside its 'Tasks run:' block (inlined blocks such as 'do:' and 'ifTrue:' count), "
                  "not from another block, which could outlive the group");
            return types_.error();
        }
        return checkStartIn(send, selector, "group start: { self crunch: chunk }");
    }
    if (!isTask(type)) {
        return nullptr;
    }
    if (const Type* answer = checkTaskWait(send, type, selector, send->arguments)) {
        return answer;
    }
    for (const Node* argument : send->arguments) {
        check(argument, nullptr);
    }
    error(selectorRange, "sema.unknownMessage", "a Task doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
    return types_.error();
}

// A failing task's waits fail with its error: the failure the task's message
// left in it (design §10.4, §5.6 item 4).
const Type* Analyzer::checkTaskWait(const KeywordSend* send, const Type* type, const std::string& selector, const std::vector<Node*>& arguments)
{
    const Type* result = canonical(type->inner);
    bool none = result->kind == TypeKind::voidType;
    auto failing = [&](const Type* answer) {
        if (type->key != nullptr) {
            noteFailure(send, selector, type->key);
        }
        return answer;
    };
    // A bare literal would be nanoseconds, which nobody means: ask for the unit.
    auto checkDuration = [&](const Node* argument) {
        if (auto literal = nodeCast<IntegerLiteral>(argument)) {
            error(argument, "sema.durationNeedsUnit",
                  "write the unit: '" + literal->text + " milliseconds' (or nanoseconds, microseconds, seconds)");
            return;
        }
        checkArgument(argument, types_.duration());
    };
    if (selector == "wait:" || selector == "wait:ifTimedOut:") {
        checkWaitOnOwnQueue(send->receiver);
    }
    if (selector == "wait:") {
        checkDuration(arguments[0]);
        const Type* answer = none ? types_.boolType() : types_.optionalOf(result);
        addSend(send, SendKind::taskOperation, selector, type, answer);
        return failing(answer);
    }
    if (selector == "wait:ifTimedOut:") {
        checkDuration(arguments[0]);
        auto literal = nodeCast<BlockLiteral>(arguments[1]);
        if (literal == nullptr || !literal->params.empty()) {
            check(arguments[1], nullptr);
            error(arguments[1], "sema.inlinedNeedsBlock", "'wait:ifTimedOut:' needs a block literal without parameters, such as '{ return 0; }'");
            return types_.error();
        }
        newBlockInfo(literal, true);
        pushScope(&literal->statements);
        const Type* gives = none ? types_.voidType() : result;
        remember(literal, checkInlinedBlock(literal, gives, !none, nullptr, {literal, send, InlinedKind::other, false, false, nullptr}));
        popScope();
        addSend(send, SendKind::taskOperation, selector, type, result);
        return failing(result);
    }
    return nullptr;
}

}
