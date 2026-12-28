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

// A class's executor is its subclasses' too, and one may inherit a class without.
void Analyzer::resolveExecutor(ClassInfo* info)
{
    const ExecutorInfo* inherited = info->superclass != nullptr ? info->superclass->executor : nullptr;
    const ExecutorInfo* written = info->decl != nullptr ? executorOf(info->decl) : nullptr;
    info->executor = inherited != nullptr ? inherited : written;
    if (written == nullptr && (inherited == nullptr || !info->isShareable)) {
        return;
    }
    const std::string marked = "'" + info->name + "' can't be @[runsOn: " + info->executor->name + "]: ";
    if (info->isProtocol) {
        info->executor = nullptr;
        error(info->decl->nameRange, "sema.invalidRunsOn", marked + "a protocol has no objects of its own; mark the classes that implement it");
    }
    else if (written != nullptr && inherited != nullptr && written != inherited) {
        error(info->decl->nameRange, "sema.invalidRunsOn", "'" + info->name + "' runs on '" + inherited->name + "', as '" + info->superclass->name + "' does, so not on '" + written->name + "'");
    }
    else if (info->isShareable) {
        info->executor = nullptr;
        // Inherited: resolveShareable reported the superclass.
        if (written != nullptr) {
            error(info->decl->nameRange, "sema.invalidRunsOn", marked + "it's @[shareable] too; its objects either take turns or stay on one thread");
        }
    }
}

void Analyzer::applyRunsOn(MessageInfo* message, const MessageDecl* decl)
{
    const ExecutorInfo* executor = executorOf(decl);
    const ClassInfo* info = message->owner;
    if (info == nullptr && message->extension != nullptr && isClass(message->extension->type)) {
        info = canonical(message->extension->type)->classInfo;
    }
    const ExecutorInfo* ofClass = info != nullptr ? info->executor : nullptr;
    if (executor == nullptr) {
        if (!message->externC && !message->isInterrupt && !message->compileTimeOnly) {
            message->executor = ofClass;
        }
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
    else if (ofClass != nullptr && ofClass != executor) {
        const std::string other = "'" + info->name + "' runs on '" + ofClass->name + "'";
        error(decl->selectorRange, "sema.invalidRunsOn", "'" + message->selector + "' can't be @[runsOn: " + executor->name + "]: " + other);
        return;
    }
    else if (ofClass == nullptr && message->isInstance && info != nullptr) {
        problem = "an object's messages all run on the same thread, so mark the whole class";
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
    if (selector != "run:" && selector != "run:wakeWith:" && selector != "assume:") {
        return refuse("sema.unknownMessage", "an executor doesn't understand '" + selector + "'; it understands " + understoodMessages(receiver));
    }
    auto literal = nodeCast<BlockLiteral>(arguments[0]);
    if (literal == nullptr || !literal->params.empty()) {
        return refuse("sema.inlinedNeedsBlock", "'" + selector + "' needs a block literal without parameters: '" + name + " " +
                                                    (selector == "assume:" ? "assume: { … }" : runExample) + "'");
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

void Analyzer::noteExecutorLoss(const Node* node, const Type* from, const Type* to)
{
    from = canonical(from);
    to = canonical(to);
    from = isOptional(from) ? canonical(from->inner) : from;
    to = isOptional(to) ? canonical(to->inner) : to;
    if (isClass(from) && isClass(to) && from->classInfo->executor != nullptr && to->classInfo->executor == nullptr) {
        executorLosses_[node->id] = {from->classInfo, to};
    }
}

namespace {

// Finds what needs an executor, with the executors that the code around it is known to run on: those of its message
// or class and of the `run:` and `assume:` blocks it's in. A block another thread runs starts again from none, as does
// one C calls. Any other block stays on the thread that made it, but may run after the `run:` around it has ended.
class ExecutorChecker {
public:
    ExecutorChecker(SemanticModel& model, DiagnosticEngine& diagnostics, const std::unordered_map<ast::NodeId, std::pair<const ClassInfo*, const Type*>>& losses)
        : model_(model), diagnostics_(diagnostics), losses_(losses)
    {
        for (const auto& message : model_.messages) {
            if (message->decl != nullptr) {
                messages_[message->decl] = message.get();
            }
        }
        for (const auto& info : model_.classes) {
            if (info->decl != nullptr) {
                classes_[info->decl] = info.get();
            }
        }
    }

    void run(const Node* root)
    {
        std::vector<std::pair<const Node*, Known>> pending{{root, {}}};
        while (!pending.empty()) {
            const Node* node = pending.back().first;
            known_ = std::move(pending.back().second);
            pending.pop_back();
            if (node == nullptr) {
                continue;
            }
            enter(node);
            const SendInfo* send = model_.sendOf(node);
            if (send != nullptr) {
                checkSend(node, *send);
            }
            if (const KeywordSend* setter = model_.writeBackOf(node)) {
                checkSend(node, *model_.sendOf(setter));
            }
            checkUse(node);
            const bool runs = send != nullptr && (send->op == "run:" || send->op == "run:wakeWith:" || send->op == "assume:") && send->executor != nullptr;
            for (const ChildRef& child : childrenOf(node)) {
                pending.push_back({child.node, known_});
                if (runs && child.node == static_cast<const KeywordSend*>(node)->arguments[0]) {
                    pending.back().second.here.push_back(send->executor);
                }
            }
        }
    }

private:
    struct Known {
        std::vector<const ExecutorInfo*> here;
        // What the code around `block`, the innermost block that isn't inlined, runs on.
        std::vector<const ExecutorInfo*> outside;
        const BlockInfo* block = nullptr;
        // The class whose `self` this is.
        const ClassInfo* self = nullptr;
    };

    static bool contains(const std::vector<const ExecutorInfo*>& list, const ExecutorInfo* executor)
    {
        return std::find(list.begin(), list.end(), executor) != list.end();
    }

    bool runsOn(const ExecutorInfo* executor) const { return contains(known_.here, executor) || contains(known_.outside, executor); }

    static const ClassInfo* classOf(const Type* type)
    {
        type = type != nullptr ? canonical(type) : nullptr;
        type = type != nullptr && isOptional(type) ? canonical(type->inner) : type;
        return type != nullptr && isClass(type) ? type->classInfo : nullptr;
    }

    void enter(const Node* node)
    {
        const auto start = [&](const ExecutorInfo* executor, const ClassInfo* self) {
            known_ = {};
            known_.self = self;
            if (executor != nullptr) {
                known_.here.push_back(executor);
            }
        };
        if (node->kind == NodeKind::messageDecl) {
            const auto found = messages_.find(node);
            if (found == messages_.end()) {
                start(nullptr, nullptr);
                return;
            }
            const MessageInfo* message = found->second;
            start(message->executor, message->owner != nullptr ? message->owner : message->extension != nullptr ? classOf(message->extension->type) : nullptr);
        }
        else if (node->kind == NodeKind::classDecl) {
            const auto found = classes_.find(node);
            start(found != classes_.end() ? found->second->executor : nullptr, found != classes_.end() ? found->second : nullptr);
        }
        else if (model_.compileTimeNodes.count(node->id) != 0) {
            start(nullptr, known_.self);
        }
        else if (auto literal = nodeCast<BlockLiteral>(node)) {
            const BlockInfo* block = model_.blockOf(literal);
            if (block == nullptr || block->inlined) {
                return;
            }
            if (model_.startedBlocks.count(block) != 0 || model_.cFunctionBlocks.count(block) != 0) {
                start(nullptr, known_.self);
                return;
            }
            known_.outside.insert(known_.outside.end(), known_.here.begin(), known_.here.end());
            known_.here.clear();
            known_.block = block;
        }
    }

    // Whether the code is known to run there; `name` is what a trap calls the need.
    bool has(const ExecutorInfo* executor, const std::string& name)
    {
        if (contains(known_.here, executor)) {
            return true;
        }
        if (!contains(known_.outside, executor)) {
            return false;
        }
        auto& needs = model_.blockExecutors[known_.block];
        if (std::none_of(needs.begin(), needs.end(), [&](const auto& each) { return each.first == executor; })) {
            needs.push_back({executor, name});
        }
        return true;
    }

    void error(const Node* node, const char* code, const std::string& message) { diagnostics_.error(node->range, code, message); }

    void needClass(const Node* node, const ClassInfo* info, const std::string& name, const std::string& does, const std::string& instead = "do it")
    {
        if (info != nullptr && info->executor != nullptr && !has(info->executor, name)) {
            const std::string& executor = info->executor->name;
            error(node, "sema.wrongExecutor",
                  "'" + info->name + "' is @[runsOn: " + executor + "], and this code may run on another thread, so it can't " + does + "; " + instead +
                      " in a '@[runsOn: " + executor + "]' message or inside '" + executor + " " + runExample + "'");
        }
    }

    void checkSend(const Node* node, const SendInfo& send)
    {
        if (send.executor != nullptr) {
            checkOperation(node, send);
            return;
        }
        const MessageInfo* target = send.target;
        if (send.kind == SendKind::taskOperation && send.op.rfind("wait", 0) == 0) {
            checkWait(node);
            return;
        }
        if (target != nullptr && target->isAsync) {
            return;
        }
        const std::string selector = target != nullptr ? target->selector : "";
        const ClassInfo* owner = target != nullptr && target->owner != nullptr ? target->owner : target != nullptr && target->extension != nullptr ? classOf(target->extension->type) : nullptr;
        const std::string sends = "send it '" + selector + "' plainly";
        const std::string instead = "make '" + selector + "' @[async] and send it with 'async', or send it";
        if (target != nullptr && target->executor != nullptr) {
            if (owner != nullptr && owner->executor == target->executor) {
                needClass(node, owner, selector, sends, instead);
            }
            else if (const std::string& name = target->executor->name; !has(target->executor, selector)) {
                error(node, "sema.wrongExecutor",
                      "'" + selector + "' is @[runsOn: " + name + "], and this code may run on another thread; make it @[async] too and send it with "
                      "'async', or send it from a '@[runsOn: " + name + "]' message or inside '" + name + " " + runExample + "'");
            }
            return;
        }
        switch (send.kind) {
        case SendKind::directMethodCall:
        case SendKind::vtableCall:
        case SendKind::superCall:
        case SendKind::classStaticCall:
        case SendKind::classVtableCall:
            // Inherited from a class that runs anywhere, or generated.
            if (target != nullptr && !target->externC && !target->compileTimeOnly) {
                needClass(node, send.classInfo, selector, sends, "send it");
            }
            break;
        case SendKind::newObject:
        case SendKind::constructObject:
            needNew(node, send.classInfo, send.fields);
            break;
        default:
            break;
        }
        if (send.field != nullptr && send.field->threadLocal == nullptr) {
            const ClassInfo* holder = classOf(model_.typeOf(sendReceiver(node)));
            holder = holder != nullptr && holder->executor != nullptr ? holder : send.field->owner;
            needClass(node, holder, send.field->name, "use its field '" + send.field->name + "'");
        }
    }

    // An object, and those that its fields start with.
    void needNew(const Node* node, const ClassInfo* info, const std::vector<const FieldInfo*>& given = {})
    {
        if (info == nullptr) {
            return;
        }
        needClass(node, info, info->name, "make one");
        for (const FieldInfo& field : info->fields) {
            const bool isGiven = std::any_of(given.begin(), given.end(), [&](const FieldInfo* each) { return each->index == field.index; });
            if (field.constructsDefault && !isGiven) {
                needNew(node, classOf(field.type));
            }
        }
    }

    void checkUse(const Node* node)
    {
        if (const auto field = model_.fieldRefs.find(node->id); field != model_.fieldRefs.end() && field->second->threadLocal == nullptr) {
            const ClassInfo* holder = nullptr;
            if (auto access = nodeCast<FieldAccess>(node)) {
                holder = classOf(model_.typeOf(access->receiver));
            }
            holder = holder != nullptr && holder->executor != nullptr ? holder : field->second->owner;
            needClass(node, holder, field->second->name, "use its field '" + field->second->name + "'");
        }
        if (const auto field = model_.selfFieldRefs.find(node->id); field != model_.selfFieldRefs.end() && field->second->threadLocal == nullptr) {
            needClass(node, known_.self, field->second->name, "use its field '" + field->second->name + "'");
        }
        if (const auto object = model_.defaultObjects.find(node->id); object != model_.defaultObjects.end()) {
            needNew(node, object->second);
        }
        const auto loss = losses_.find(node->id);
        if (loss != losses_.end()) {
            needSeenAs(node, loss->second.first, typeName(loss->second.second));
        }
        else if (const auto narrowed = model_.supportedReads.find(node->id); narrowed != model_.supportedReads.end()) {
            const LocalInfo* local = model_.localOf(node);
            const ClassInfo* seen = classOf(model_.typeOf(node));
            const ClassInfo* info = local != nullptr ? classOf(local->type) : nullptr;
            if (seen != nullptr && seen->executor == nullptr) {
                needSeenAs(node, info, seen->name);
            }
        }
    }

    void needSeenAs(const Node* node, const ClassInfo* info, const std::string& type)
    {
        needClass(node, info, type, "use it as a '" + type + "', which doesn't say where it runs");
    }

    void checkOperation(const Node* node, const SendInfo& send)
    {
        const std::string& name = send.executor->name;
        const bool here = runsOn(send.executor);
        if (send.op == "run:" || send.op == "run:wakeWith:") {
            if (here) {
                error(node, "sema.wrongExecutor", "this code runs on '" + name + "' already");
            }
        }
        else if (send.op != "stop" && send.op != "assume:" && !here) {
            error(node, "sema.wrongExecutor",
                  "'" + send.op + "' does the work of '" + name + "', so it belongs in a '@[runsOn: " + name + "]' message or inside '" + name + " " + runExample + "'");
        }
    }

    void checkWait(const Node* node)
    {
        const Node* task = sendReceiver(node);
        while (auto marked = nodeCast<AttributedExpr>(task)) {
            task = marked->expression;
        }
        const SendInfo* sent = model_.sendOf(task);
        if (sent != nullptr && sent->target != nullptr && sent->target->isAsync && sent->target->executor != nullptr && runsOn(sent->target->executor)) {
            error(node, "sema.waitOnOwnQueue",
                  "this code runs on '" + sent->target->executor->name + "', and so does the task it's waiting for, which could never start; "
                  "answer the Task instead of waiting, or send a plain (not @[async]) message");
        }
    }

    SemanticModel& model_;
    DiagnosticEngine& diagnostics_;
    const std::unordered_map<ast::NodeId, std::pair<const ClassInfo*, const Type*>>& losses_;
    std::unordered_map<const Node*, const MessageInfo*> messages_;
    std::unordered_map<const Node*, const ClassInfo*> classes_;
    Known known_;
};

}

void Analyzer::checkExecutors()
{
    if (model_.executors.empty()) {
        return;
    }
    ExecutorChecker checker(model_, diagnostics_, executorLosses_);
    if (!isBlockCheck_) {
        checker.run(unit_);
    }
    for (const auto& copy : model_.genericCopies) {
        if (isChecked(Origin{nullptr, false, "", copy.get()})) {
            checker.run(copy->tree);
        }
    }
}

}
