// Tasks and durations (design §10.4, stage 1): `{ … } start` runs a block on
// another thread and answers a `Task of: R`; `t wait`, `t wait: d`,
// `t wait: d ifTimedOut: { … }` and `t isDone`; `n milliseconds` and friends
// make a `Duration`. A started block copies what it captures and may not change
// it, and everything it captures or answers must be shareable.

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

const char* const taskMessages = "wait, wait:, wait:ifTimedOut: and isDone";

bool mutatesReceiver(SendKind kind)
{
    switch (kind) {
    case SendKind::containerAdd:
    case SendKind::containerAtPut:
    case SendKind::containerRemove:
    case SendKind::arrayRemoveLast:
        return true;
    default:
        return false;
    }
}

}

std::string Analyzer::notShareable(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return "";
    }
    switch (type->kind) {
    case TypeKind::classType:
        return "it's an object, and another task could change it at the same time";
    case TypeKind::block:
    case TypeKind::blockToInfer:
        return "a block can reach variables another task could change";
    case TypeKind::pointer:
    case TypeKind::slice:
        return "it points at memory another task could change";
    case TypeKind::taskGroup:
        return "a group belongs to its 'Tasks run:' block; give the task its own 'Tasks run:' for nested work";
    case TypeKind::array:
    case TypeKind::set:
    case TypeKind::dictionary:
    case TypeKind::fixedArray:
    case TypeKind::optional:
        return type->inner != nullptr ? notShareable(type->inner) : "";
    case TypeKind::hashtable: {
        std::string key = type->key != nullptr ? notShareable(type->key) : "";
        return !key.empty() ? key : notShareable(type->inner);
    }
    case TypeKind::record:
        for (const FieldInfo& field : type->record->fields) {
            std::string why = notShareable(field.type);
            if (!why.empty()) {
                return "its field '" + field.name + "' can't be shared: " + why;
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
    auto rootLocal = [&](const Node* node) -> const LocalInfo* {
        while (auto access = nodeCast<FieldAccess>(node)) {
            node = access->receiver;
        }
        return model_.localOf(node);
    };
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
        auto send = model_.sends.find(node->id);
        if (send != model_.sends.end() && mutatesReceiver(send->second.kind)) {
            const Node* receiver = nullptr;
            if (auto keyword = nodeCast<KeywordSend>(node)) {
                receiver = keyword->receiver;
            }
            else if (auto unary = nodeCast<UnarySend>(node)) {
                receiver = unary->receiver;
            }
            const LocalInfo* target = receiver != nullptr ? rootLocal(receiver) : nullptr;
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

const Type* Analyzer::checkTaskUnary(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    const Type* type = canonical(receiver);
    if (isInteger(type) && type->distinctOf == nullptr && receiver != types_.duration()) {
        for (const DurationUnit& unit : durationUnits) {
            if (selector == unit.selector) {
                addSend(send, SendKind::taskOperation, selector, receiver, types_.duration());
                return types_.duration();
            }
        }
        return nullptr;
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
              type->kind == TypeKind::meta ? "'Tasks' understands 'run: { [group] … }'" : "a task group understands 'start: { … }'");
        return types_.error();
    }
    if (!isTask(type)) {
        return nullptr;
    }
    if (selector == "wait") {
        addSend(send, SendKind::taskOperation, selector, type, type->inner);
        return type->inner;
    }
    if (selector == "isDone") {
        addSend(send, SendKind::taskOperation, selector, type, types_.boolType());
        return types_.boolType();
    }
    error(send->selectorRange, "sema.unknownMessage", "a Task doesn't understand '" + selector + "'; it understands " + taskMessages);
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
    if (message->isInstance && message->owner != nullptr) {
        error(decl->selectorRange, "sema.invalidAsync",
              "an @[async] instance message would let another task use 'self' (a '" + message->owner->name +
                  "') while this one does; make it @[static] and pass the values it needs");
        return;
    }
    bool shareable = true;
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

const Type* Analyzer::sentType(const Node* site, const MessageInfo* target)
{
    if (!target->isAsync) {
        return target->returnType;
    }
    if (context_.compileTime) {
        error(site, "sema.invalidAsync", "compile-time code can't start tasks; '" + target->selector + "' is @[async]");
    }
    return types_.taskOf(canonical(target->returnType));
}

// The block runs in place with a fresh group; `group start: { … }` starts a task
// in it, and the group waits for all of them when the block is left, however
// it's left (the end, `return`, `break`, `continue`).
const Type* Analyzer::checkTasksRun(const KeywordSend* send, const Type* expected)
{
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
    pushScope();
    LocalInfo* group = declareLocal(param->name, types_.taskGroup(), param, param->range);
    group->readOnly = true;
    info->params.push_back(group);
    model_.localRefs[param->id] = group;
    taskGroupHomes_[group] = context_.block;
    const Type* value = checkBlockValue(literal->statements, expected, false);
    popScope();
    remember(literal, value);
    addSend(send, SendKind::taskOperation, send->selector, types_.taskGroup(), value);
    return value;
}

const Type* Analyzer::checkTaskKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    const Type* type = canonical(receiver);
    const std::string& selector = send->selector;
    if (type->kind == TypeKind::meta && type->instance == types_.taskGroup()) {
        if (selector == "run:") {
            return checkTasksRun(send, expected);
        }
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        error(send->partRanges.empty() ? send->range : send->partRanges.front(), "sema.unknownMessage",
              "'Tasks' doesn't understand '" + selector + "'; it understands 'run: { [group] … }'");
        return types_.error();
    }
    if (type->kind == TypeKind::taskGroup) {
        const Type* block = check(send->arguments[0], nullptr);
        if (selector != "start:") {
            for (size_t i = 1; i < send->arguments.size(); ++i) {
                check(send->arguments[i], nullptr);
            }
            error(send->partRanges.empty() ? send->range : send->partRanges.front(), "sema.unknownMessage",
                  "a task group doesn't understand '" + selector + "'; it understands 'start: { … }'");
            return types_.error();
        }
        const LocalInfo* group = model_.localOf(send->receiver);
        auto home = group != nullptr ? taskGroupHomes_.find(group) : taskGroupHomes_.end();
        if (home == taskGroupHomes_.end() || home->second != context_.block) {
            error(send->receiver, "sema.groupOutsideRun",
                  "'start:' must be sent to the group directly inside its 'Tasks run:' block (inlined blocks such as 'do:' and 'ifTrue:' count), "
                  "not from another block, which could outlive the group");
            return types_.error();
        }
        if (block == types_.error()) {
            return types_.error();
        }
        if (!isBlock(block)) {
            error(send->arguments[0], "sema.startNeedsBlock", "'start:' needs a block literal without parameters, such as 'group start: { self crunch: chunk }'");
            return types_.error();
        }
        const Type* task = checkStartedLiteral(send->arguments[0], canonical(block), "start:", "group start: { self crunch: chunk }");
        if (task != types_.error()) {
            addSend(send, SendKind::taskOperation, selector, canonical(block), task);
        }
        return task;
    }
    if (!isTask(type)) {
        return nullptr;
    }
    const Type* result = canonical(type->inner);
    bool none = result->kind == TypeKind::voidType;
    // A bare literal would be nanoseconds, which nobody means: ask for the unit.
    auto checkDuration = [&](const Node* argument) {
        if (auto literal = nodeCast<IntegerLiteral>(argument)) {
            error(argument, "sema.durationNeedsUnit",
                  "write the unit: '" + literal->text + " milliseconds' (or nanoseconds, microseconds, seconds)");
            return;
        }
        checkArgument(argument, types_.duration());
    };
    if (selector == "wait:") {
        checkDuration(send->arguments[0]);
        const Type* answer = none ? types_.boolType() : types_.optionalOf(result);
        addSend(send, SendKind::taskOperation, selector, type, answer);
        return answer;
    }
    if (selector == "wait:ifTimedOut:") {
        checkDuration(send->arguments[0]);
        auto literal = nodeCast<BlockLiteral>(send->arguments[1]);
        if (literal == nullptr || !literal->params.empty()) {
            check(send->arguments[1], nullptr);
            error(send->arguments[1], "sema.inlinedNeedsBlock", "'wait:ifTimedOut:' needs a block literal without parameters, such as '{ 0 }'");
            return types_.error();
        }
        if (none) {
            newBlockInfo(literal, true);
            pushScope();
            checkStatements(literal->statements);
            popScope();
            remember(literal, types_.voidType());
        }
        else {
            const Type* value = checkInlinedBranch(literal, "wait:ifTimedOut:", result);
            if (!alwaysReturns(literal->statements)) {
                requireAssignable(literal, value, result, "produce");
            }
        }
        addSend(send, SendKind::taskOperation, selector, type, result);
        return result;
    }
    for (const Node* argument : send->arguments) {
        check(argument, nullptr);
    }
    error(send->partRanges.empty() ? send->range : send->partRanges.front(), "sema.unknownMessage",
          "a Task doesn't understand '" + selector + "'; it understands " + taskMessages);
    return types_.error();
}

}
