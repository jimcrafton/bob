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
    if (isBlock(type) && selector == "start") {
        auto literal = nodeCast<BlockLiteral>(send->receiver);
        if (literal == nullptr || !literal->params.empty()) {
            error(send->receiver, "sema.startNeedsBlock",
                  "'start' needs a block literal without parameters, such as '{ self crunch: chunk } start', so the compiler can check what it uses");
            return types_.error();
        }
        const BlockInfo* info = model_.blockOf(literal);
        const Type* result = type->result != nullptr ? canonical(type->result) : types_.voidType();
        std::string why = notShareable(result);
        if (!why.empty()) {
            error(send->receiver, "sema.notShareable", "a started block can't answer a '" + typeName(result) + "': " + why);
        }
        if (info != nullptr) {
            model_.startedBlocks.insert(info);
            checkStartedBlock(literal, info);
        }
        const Type* task = types_.taskOf(result);
        addSend(send, SendKind::taskOperation, selector, receiver, task);
        return task;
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

const Type* Analyzer::checkTaskKeyword(const KeywordSend* send, const Type* receiver)
{
    const Type* type = canonical(receiver);
    if (!isTask(type)) {
        return nullptr;
    }
    const std::string& selector = send->selector;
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
