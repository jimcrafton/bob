// Executors (docs/semantics.md "Executors"): `@[executor] ui;` names the thread that does some
// work, `ui run: { … }` makes the running thread that one for the length of the block, and a
// message marked `@[runsOn: ui]` is only sent by code known to run there, or with `async`.
#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

using namespace ast;

void Analyzer::declareExecutor(const ExpressionStmt* declaration)
{
    auto name = nodeCast<Identifier>(declaration->expression);
    if (name == nullptr) {
        error(declaration, "sema.invalidExecutor", "an executor is declared by its name alone: '@[executor] ui;'");
        return;
    }
    if (declaredHere(name->name) || name->name == "compiler") {
        error(name, "sema.redeclared", "'" + name->name + "' is already declared");
        return;
    }
    if (options_.freestanding) {
        error(name, "sema.platformHosted", "'@[executor]' needs an operating system's threads; a freestanding program has none");
    }
    for (const Attribute* attribute : declaration->attributes) {
        if (attribute->name != "executor") {
            error(attribute, "sema.invalidAttribute", "'@[" + attribute->name + "]' doesn't go on an executor");
        }
        else if (attribute->value != nullptr) {
            error(attribute, "sema.invalidAttribute", "'@[executor]' takes no value");
        }
    }
    auto info = std::make_unique<ExecutorInfo>();
    info->name = name->name;
    info->decl = declaration;
    info->nameRange = name->range;
    info->origin = currentOrigin();
    const std::string& unit = unitModule_ != nullptr ? unitModule_->name : model_.program.name;
    info->symbolName = "bob." + unit + ".executor." + (space_.empty() ? "" : space_ + ".") + info->name;
    model_.executorRefs[name->id] = info.get();
    model_.executors.push_back(std::move(info));
}

const Type* Analyzer::useExecutor(const Node* node, const ExecutorInfo* info)
{
    model_.executorRefs[node->id] = info;
    return types_.metaOf(types_.executor());
}

// `@[runsOn: ui]`, `@[runsOn: shapes.ui]`.
const ExecutorInfo* Analyzer::executorOf(const Node* declaration)
{
    for (const Attribute* attribute : declaration->attributes) {
        if (attribute->name != "runsOn") {
            continue;
        }
        const std::string name = attribute->value != nullptr ? dottedName(attribute->value) : std::string();
        if (name.empty()) {
            error(attribute, "sema.invalidAttribute", "'@[runsOn: ui]' takes the name of an executor, declared at unit level: '@[executor] ui;'");
            return nullptr;
        }
        const Declaration declared = lookupName(name, attribute->value->range);
        if (declared.executor == nullptr) {
            error(attribute->value, "sema.unknownExecutor",
                  "'" + name + "' isn't an executor" + (declared ? "" : " declared here") + "; declare one at unit level: '@[executor] ui;'");
            return nullptr;
        }
        noteName(attribute->value, declared);
        model_.executorRefs[attribute->value->id] = declared.executor;
        return declared.executor;
    }
    return nullptr;
}

void Analyzer::applyRunsOn(MessageInfo* message, const MessageDecl* decl)
{
    const ExecutorInfo* executor = executorOf(decl);
    if (executor == nullptr) {
        return;
    }
    const char* problem = nullptr;
    if (message->isMain) {
        problem = "'main' starts on the program's first thread; use 'run: { … }' in it";
    }
    else if (message->compileTimeOnly) {
        problem = "compile-time code runs inside the compiler, not on the program's threads";
    }
    else if (message->externC) {
        problem = "C calls it from whatever thread it likes";
    }
    else if (message->isInterrupt) {
        problem = "an interrupt handler runs when the CPU enters it";
    }
    else if (unitProgram_ == &model_.platform) {
        problem = "a Platform hook is called by the runtime";
    }
    else if (message->isInstance && message->self != nullptr && isClass(message->self->type)) {
        problem = "it goes on a unit's own messages, @[static] ones and those that extend a value type, not on an object's";
    }
    if (problem != nullptr) {
        error(decl->selectorRange, "sema.invalidRunsOn", "'" + message->selector + "' can't be @[runsOn: " + executor->name + "]: " + problem);
        return;
    }
    message->executor = executor;
}

namespace {

constexpr const char* runExample = "run: { … }";

}

const Type* Analyzer::checkExecutorSend(const Node* send, const std::string& selector, const std::vector<Node*>& arguments, const Type* expected)
{
    const Type* receiver = types_.metaOf(types_.executor());
    const auto named = model_.executorRefs.find(sendReceiver(send)->id);
    const auto refuse = [&](const char* code, const std::string& message) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(send, code, message);
        return types_.error();
    };
    if (named == model_.executorRefs.end()) {
        return refuse("sema.notAValue", "an executor is used by its name, as in 'ui " + std::string(runExample) + "'");
    }
    const std::string& name = named->second->name;
    if (context_.compileTime) {
        return refuse("sema.invalidThread", "compile-time code runs inside the compiler, on no thread of the program, so it can't use '" + name + "'");
    }
    const auto done = [&](const Type* result) {
        addSend(send, SendKind::executorOperation, selector, receiver, result);
        model_.sends[send->id].executor = named->second;
        return result;
    };
    if (selector == "stop" || selector == "runUntilStopped") {
        return done(types_.voidType());
    }
    if (selector == "runPending") {
        return done(types_.boolType());
    }
    if (selector != "run:" && selector != "run:wakeWith:") {
        return refuse("sema.unknownMessage", "an executor doesn't understand '" + selector + "'; it understands " + understoodMessages(receiver));
    }
    auto literal = nodeCast<BlockLiteral>(arguments[0]);
    if (literal == nullptr || !literal->params.empty()) {
        return refuse("sema.inlinedNeedsBlock", "'" + selector + "' needs a block literal without parameters: '" + name + " " + runExample + "'");
    }
    const bool used = statementExpression_ != send;
    if (arguments.size() == 2) {
        const Type* wake = check(arguments[1], nullptr);
        if (wake != types_.error()) {
            if (!isBlock(wake)) {
                error(arguments[1], "sema.startNeedsBlock", "'wakeWith:' needs a block literal without parameters, which wakes your loop");
            }
            else if (const Type* task = checkStartedLiteral(arguments[1], canonical(wake), "wakeWith:", "wakeWith: { self wakeLoop; }");
                     task != types_.error() && canonical(task->inner)->kind != TypeKind::voidType) {
                error(arguments[1], "sema.typeMismatch", "the block of 'wakeWith:' answers nothing; end it with ';'");
            }
        }
    }
    newBlockInfo(literal, true);
    pushScope(literal);
    keyScope(&literal->statements);
    const Type* value = checkInlinedBlock(literal, nullptr, used, expected, {literal, static_cast<const KeywordSend*>(send), InlinedKind::other, false, false, nullptr});
    popScope();
    remember(literal, value);
    return done(value);
}

// Every send that needs an executor, with the executors that the code around it is known to run on: those of
// its message and of the `run:` blocks it's in. A block another thread runs starts again from none, as does one
// C calls. Any other block stays on the thread that made it, since blocks aren't shareable.
void Analyzer::checkExecutors()
{
    if (model_.executors.empty()) {
        return;
    }
    using Known = std::vector<const ExecutorInfo*>;
    const auto runsOn = [](const Known& known, const ExecutorInfo* executor) { return std::find(known.begin(), known.end(), executor) != known.end(); };
    std::unordered_map<const Node*, const ExecutorInfo*> ofMessage;
    for (const auto& message : model_.messages) {
        if (message->executor != nullptr && message->decl != nullptr) {
            ofMessage[message->decl] = message->executor;
        }
    }
    const auto checkTarget = [&](const Node* node, const SendInfo& send, const Known& known) {
        const MessageInfo* target = send.target;
        if (target != nullptr && target->executor != nullptr && !target->isAsync && !runsOn(known, target->executor)) {
            const std::string& name = target->executor->name;
            error(node, "sema.wrongExecutor",
                  "'" + target->selector + "' is @[runsOn: " + name + "], and this code may run on another thread; make it @[async] too and send it with "
                  "'async', or send it from a '@[runsOn: " + name + "]' message or inside '" + name + " " + runExample + "'");
        }
    };
    std::vector<std::pair<const Node*, Known>> pending{{unit_, {}}};
    while (!pending.empty()) {
        const Node* node = pending.back().first;
        Known known = std::move(pending.back().second);
        pending.pop_back();
        if (node == nullptr) {
            continue;
        }
        if (node->kind == NodeKind::messageDecl) {
            const auto found = ofMessage.find(node);
            known = found != ofMessage.end() ? Known{found->second} : Known{};
        }
        else if (model_.compileTimeNodes.count(node->id) != 0) {
            known.clear();
        }
        else if (auto literal = nodeCast<BlockLiteral>(node)) {
            const BlockInfo* block = model_.blockOf(literal);
            if (block != nullptr && (model_.startedBlocks.count(block) != 0 || model_.cFunctionBlocks.count(block) != 0)) {
                known.clear();
            }
        }
        const SendInfo* send = model_.sendOf(node);
        const Node* runs = nullptr;
        if (send != nullptr) {
            checkTarget(node, *send, known);
            if (send->executor != nullptr) {
                const std::string& name = send->executor->name;
                const bool here = runsOn(known, send->executor);
                if (send->op == "run:" || send->op == "run:wakeWith:") {
                    runs = static_cast<const KeywordSend*>(node)->arguments[0];
                    if (here) {
                        error(node, "sema.wrongExecutor", "this code runs on '" + name + "' already");
                    }
                }
                else if (send->op != "stop" && !here) {
                    error(node, "sema.wrongExecutor",
                          "'" + send->op + "' does the work of '" + name + "', so it belongs in a '@[runsOn: " + name + "]' message or inside '" + name + " " +
                              runExample + "'");
                }
            }
            else if (send->kind == SendKind::taskOperation && send->op.rfind("wait", 0) == 0) {
                const Node* task = sendReceiver(node);
                while (auto marked = nodeCast<AttributedExpr>(task)) {
                    task = marked->expression;
                }
                const SendInfo* sent = model_.sendOf(task);
                if (sent != nullptr && sent->target != nullptr && sent->target->isAsync && sent->target->executor != nullptr && runsOn(known, sent->target->executor)) {
                    error(node, "sema.waitOnOwnQueue",
                          "this code runs on '" + sent->target->executor->name + "', and so does the task it's waiting for, which could never start; "
                          "answer the Task instead of waiting, or send a plain (not @[async]) message");
                }
            }
        }
        if (const KeywordSend* setter = model_.writeBackOf(node)) {
            checkTarget(node, *model_.sendOf(setter), known);
        }
        // `for x in obj`, which is a send of `do:`.
        if (const auto loop = model_.forDoLoops.find(node->id); loop != model_.forDoLoops.end()) {
            if (const SendInfo* walk = model_.sendOf(loop->second->send)) {
                checkTarget(node, *walk, known);
            }
        }
        for (const ChildRef& child : childrenOf(node)) {
            pending.push_back({child.node, known});
            if (runs != nullptr && child.node == runs) {
                pending.back().second.push_back(send->executor);
            }
        }
    }
}

}
