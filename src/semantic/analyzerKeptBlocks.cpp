// `sema.blockHoldsSelf`: a block that holds `self` and that `self` holds, so neither is ever freed
// (docs/semantics.md "Blocks that hold `self`").
//
// Each message gets a graph of what holds what: `self`, the parameters, the variables, the fields of `self`, and the
// objects and blocks its code makes. What `self` reaches in it is kept by `self`. A parameter it reaches is the message's
// summary (`MessageInfo::paramHeld`, `@[holds:]` in an interface), which its senders use in turn.

#include "analyzerInternal.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <tuple>

namespace bob::sema::detail {

namespace {

// Whether a value of the type can hold a block, itself or through an object.
bool canHold(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return false;
    }
    switch (type->kind) {
    case TypeKind::blank:
    case TypeKind::block:
    case TypeKind::classType:
    case TypeKind::payloadEnum:
        return true;
    case TypeKind::record:   // a tuple is one
        return type->record != nullptr && std::any_of(type->record->fields.begin(), type->record->fields.end(), [](const FieldInfo& field) { return canHold(field.type); });
    case TypeKind::optional:
    case TypeKind::array:
    case TypeKind::fixedArray:
    case TypeKind::dictionary:
    case TypeKind::hashtable:
    case TypeKind::set:
        return canHold(type->inner) || canHold(type->key);
    default:
        return false;
    }
}

// A variable of the type names an object or a block; one of any other type has a value of its own.
bool isShared(const Type* type)
{
    type = canonical(type);
    if (isOptional(type)) {
        type = canonical(type->inner);
    }
    return isReference(type) || isBlock(type) || isBlank(type);
}

bool isStrong(const FieldInfo* field)
{
    return field != nullptr && field->ownership == Ownership::strong && field->threadLocal == nullptr && !field->isHidden && canHold(field->type);
}

bool isWordCharacter(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

bool hasWord(std::string_view text, const std::string& word)
{
    for (size_t at = text.find(word); at != std::string_view::npos; at = text.find(word, at + 1)) {
        const size_t end = at + word.size();
        if ((at == 0 || !isWordCharacter(text[at - 1])) && (end == text.size() || !isWordCharacter(text[end]))) {
            return true;
        }
    }
    return false;
}

bool isInside(const Node* node, const Node* outer)
{
    while (node != nullptr && node != outer) {
        node = node->parent;
    }
    return node != nullptr;
}

class KeptBlocks {
public:
    KeptBlocks(SemanticModel& model, DiagnosticEngine& diagnostics, std::string_view text, bool isBlockCheck)
        : model_(model), diagnostics_(diagnostics), text_(text), isBlockCheck_(isBlockCheck)
    {
    }

    void run()
    {
        const bool hasClosures = std::any_of(model_.blockInfos.begin(), model_.blockInfos.end(),
                                             [](const auto& block) { return !block->inlined && !block->captures.empty(); });
        std::vector<MessageInfo*> messages;
        for (const auto& message : model_.messages) {
            if (message->accessorField != nullptr) {
                message->paramHeld.assign(message->params.size(), isStrong(message->accessorField));
                continue;
            }
            if (message->imported) {
                continue;
            }
            message->paramHeld.assign(message->params.size(), false);
            const bool hasBody = message->decl != nullptr && nodeCast<StatementGroup>(message->decl->body) != nullptr;
            const bool takesHolder = std::any_of(message->params.begin(), message->params.end(), [](const LocalInfo* param) { return canHold(param->type); });
            if (hasBody && message->self != nullptr && (takesHolder || hasClosures)) {
                messages.push_back(message.get());
            }
        }
        for (bool isDone = false; !isDone;) {
            isDone = true;
            for (MessageInfo* message : messages) {
                if (std::any_of(message->params.begin(), message->params.end(), [](const LocalInfo* param) { return canHold(param->type); })) {
                    analyze(message);
                    isDone = !updateSummary(message) && isDone;
                }
            }
        }
        if (!hasClosures) {
            return;
        }
        for (const MessageInfo* message : messages) {
            if (isClass(canonical(message->self->type)) && isReported(message->decl)) {
                analyze(message);
                report();
            }
        }
    }

private:
    using Values = std::set<int>;

    struct Holder {
        Values holds;
        const BlockInfo* block = nullptr;
        const FieldInfo* field = nullptr;   // of `self`
    };

    // A generic block's code is looked at once, with its own blanks.
    bool isReported(const Node* decl) const
    {
        const uint32_t copy = decl->range.copy;
        return (copy != 0) == isBlockCheck_ && (copy == 0 || model_.genericCopies[copy - 1]->isOwn);
    }

    // ---- the graph

    void analyze(const MessageInfo* message)
    {
        message_ = message;
        holders_.clear();
        byKey_.clear();
        aliases_.clear();
        self_ = holderOf(message->self);
        aliases_[message->self].insert(self_);
        for (const LocalInfo* param : message->params) {
            aliases_[param].insert(holderOf(param));
        }
        do {
            isChanged_ = false;
            returns_.clear();
            walkStatements(static_cast<const StatementGroup*>(message->decl->body)->statements);
        } while (isChanged_);
    }

    bool updateSummary(MessageInfo* message)
    {
        const std::map<int, int> kept = reachedFromSelf();
        bool isNew = false;
        for (size_t i = 0; i < message->params.size(); ++i) {
            if (!message->paramHeld[i] && canHold(message->params[i]->type) && kept.count(holderOf(message->params[i])) != 0) {
                message->paramHeld[i] = true;
                isNew = true;
            }
        }
        return isNew;
    }

    int holderOf(const void* key)
    {
        auto [found, isNew] = byKey_.emplace(key, static_cast<int>(holders_.size()));
        if (isNew) {
            holders_.emplace_back();
        }
        return found->second;
    }

    void hold(int holder, const Values& values)
    {
        for (int value : values) {
            if (value != holder && holders_[holder].holds.insert(value).second) {
                isChanged_ = true;
            }
        }
    }

    void hold(const Values& holders, const Values& values)
    {
        for (int holder : holders) {
            hold(holder, values);
        }
    }

    // What `self` holds, directly or not, and the one of its own that leads there.
    std::map<int, int> reachedFromSelf() const
    {
        std::map<int, int> from;
        std::vector<int> pending;
        for (int value : holders_[self_].holds) {
            from.emplace(value, value);
            pending.push_back(value);
        }
        for (size_t i = 0; i < pending.size(); ++i) {
            for (int value : holders_[pending[i]].holds) {
                if (value != self_ && from.emplace(value, from.at(pending[i])).second) {
                    pending.push_back(value);
                }
            }
        }
        return from;
    }

    // An object or block of its own at each place in the code, held by `holders`.
    Values made(const Node* node, const Values& holders = {})
    {
        const int value = holderOf(node);
        hold(holders, {value});
        return {value};
    }

    // ---- variables and fields

    Values valuesOf(const LocalInfo* local)
    {
        if (local == nullptr || !canHold(local->type)) {
            return {};
        }
        if (isShared(local->type) || local->isLockedValue || local->isParameter || local == message_->self) {
            return aliases_[local];
        }
        return {holderOf(local)};
    }

    void assign(const LocalInfo* local, const Values& values)
    {
        if (local == nullptr || !canHold(local->type)) {
            return;
        }
        if (!isShared(local->type) && !local->isLockedValue) {
            hold(holderOf(local), values);
            return;
        }
        for (int value : values) {
            isChanged_ = aliases_[local].insert(value).second || isChanged_;
        }
    }

    Values fieldOf(const Node* node, const Values& objects, const FieldInfo* field)
    {
        if (!isStrong(field)) {
            return made(node);
        }
        Values result;
        for (int object : objects) {
            if (object == self_) {
                const int value = holderOf(field);
                holders_[value].field = field;
                hold(self_, {value});
                result.insert(value);
            }
            else {
                result.merge(made(node, {object}));
            }
        }
        return result;
    }

    void store(const Node* node, const Values& objects, const FieldInfo* field, const Values& values)
    {
        if (isStrong(field) && !values.empty()) {
            hold(fieldOf(node, objects, field), values);
        }
    }

    // ---- expressions: what the value may be

    Values valuesOf(const Node* node)
    {
        if (node == nullptr) {
            return {};
        }
        switch (node->kind) {
        case NodeKind::attributedExpr:
            return model_.compileTimeNodes.count(node->id) != 0 ? Values{} : valuesOf(static_cast<const AttributedExpr*>(node)->expression);
        case NodeKind::superExpr:
            return {self_};
        case NodeKind::selfExpr:
        case NodeKind::identifier:
            if (auto field = model_.selfFieldRefs.find(node->id); field != model_.selfFieldRefs.end()) {
                return fieldOf(node, {self_}, field->second);
            }
            return valuesOf(model_.localOf(node));
        case NodeKind::fieldAccess: {
            const Values objects = valuesOf(static_cast<const FieldAccess*>(node)->receiver);
            auto field = model_.fieldRefs.find(node->id);
            return field != model_.fieldRefs.end() ? fieldOf(node, objects, field->second) : made(node);
        }
        case NodeKind::arrayLiteral:
        case NodeKind::tupleLiteral: {
            const Values list = made(node);
            for (const ChildRef& child : childrenOf(node)) {
                hold(list, valuesOf(child.node));
            }
            return list;
        }
        case NodeKind::blockLiteral:
            return valuesOfBlock(static_cast<const BlockLiteral*>(node));
        case NodeKind::ifExpr: {
            auto expression = static_cast<const IfExpr*>(node);
            valuesOf(expression->condition);
            Values result = valuesOfArm(expression->thenValue);
            result.merge(valuesOfArm(expression->elseValue));
            return result;
        }
        case NodeKind::caseExpr: {
            auto cases = static_cast<const CaseExpr*>(node)->cases;
            const Values subject = valuesOf(cases->subject);
            Values result;
            for (const Node* each : cases->entries) {
                auto entry = nodeCast<CaseEntry>(each);
                auto body = entry != nullptr ? nodeCast<BlockLiteral>(entry->body) : nullptr;
                if (body != nullptr && !body->statements.empty()) {
                    bindParams(body, subject);
                    result.merge(valuesOfArm(body->statements.front()));
                }
            }
            if (cases->elseBody != nullptr) {
                result.merge(valuesOfArm(cases->elseBody));
            }
            return result;
        }
        case NodeKind::unarySend:
        case NodeKind::binarySend:
        case NodeKind::keywordSend:
            return valuesOfSend(node);
        default:
            for (const ChildRef& child : childrenOf(node)) {
                valuesOf(child.node);
            }
            return {};
        }
    }

    // An arm's value, an expression or a `fail`.
    Values valuesOfArm(const Node* arm)
    {
        if (arm->kind == NodeKind::failStmt) {
            walkStatement(arm);
            return {};
        }
        return valuesOf(arm->kind == NodeKind::expressionStmt ? static_cast<const ExpressionStmt*>(arm)->expression : arm);
    }

    // A block that is a value: it holds what it captures.
    Values valuesOfBlock(const BlockLiteral* literal)
    {
        const BlockInfo* info = model_.blockOf(literal);
        const Values block = made(literal);
        if (info != nullptr) {
            holders_[*block.begin()].block = info;
            for (const LocalInfo* captured : info->captures) {
                if (captured->ownership == Ownership::strong) {
                    hold(block, valuesOf(captured));
                }
            }
        }
        Values ignored;
        returns_.push_back(&ignored);
        walkStatements(literal->statements);
        returns_.pop_back();
        return block;
    }

    void bindParams(const Node* literal, const Values& values)
    {
        if (const BlockInfo* info = model_.blockOf(literal)) {
            for (const LocalInfo* param : info->params) {
                assign(param, values);
            }
        }
    }

    // A block whose code runs in place; as a function (D4) its `return` gives its value.
    Values valuesOfInlined(const Node* node, bool isFunction)
    {
        auto literal = nodeCast<BlockLiteral>(node);
        if (literal == nullptr) {
            return valuesOf(node);
        }
        Values result;
        if (isFunction) {
            returns_.push_back(&result);
            walkStatements(literal->statements);
            returns_.pop_back();
            return result;
        }
        for (const Node* statement : literal->statements) {
            auto last = statement == literal->statements.back() ? nodeCast<ExpressionStmt>(statement) : nullptr;
            if (last != nullptr) {
                result = valuesOf(last->expression);
            }
            else {
                walkStatement(statement);
            }
        }
        return result;
    }

    Values valuesOfArgument(const Node* argument)
    {
        const BlockInfo* info = model_.blockOf(argument);
        return info != nullptr && info->inlined ? valuesOfInlined(argument, true) : valuesOf(argument);
    }

    Values valuesOfSend(const Node* node)
    {
        const SendInfo* send = model_.sendOf(node);
        const Node* receiver = sendReceiver(node);
        std::vector<const Node*> arguments;
        if (auto binary = nodeCast<BinarySend>(node)) {
            arguments.push_back(binary->argument);
        }
        else if (auto keyword = nodeCast<KeywordSend>(node)) {
            arguments.assign(keyword->arguments.begin(), keyword->arguments.end());
        }
        const Failure* failure = model_.failureOf(node);
        Values handled;
        if (failure != nullptr && failure->handler != nullptr) {
            handled = valuesOfInlined(failure->handler, false);
        }
        if (send == nullptr) {
            valuesOf(receiver);
            for (const Node* argument : arguments) {
                valuesOfArgument(argument);
            }
            return handled;
        }
        if (send->kind == SendKind::failureHandler) {
            return valuesOf(receiver);
        }
        if (send->kind == SendKind::blockInvoke || send->kind == SendKind::cFunctionInvoke) {
            arguments.assign(send->arguments.begin(), send->arguments.end());
        }
        if (send->kind == SendKind::blockContext) {
            const BlockContextInfo& context = model_.blockContexts.at(node->id);
            for (size_t i = 0; i < context.locals.size(); ++i) {
                assign(context.locals[i], valuesOf(context.initializers[i]));
            }
            return valuesOf(receiver);
        }

        const Values object = valuesOf(receiver);
        switch (send->kind) {
        case SendKind::inlineIfNil:
        case SendKind::lockOperation:
            for (const Node* argument : arguments) {
                bindParams(argument, object);
            }
            break;
        case SendKind::inlineDo:
            bindParams(arguments.back(), made(arguments.back(), object));
            break;
        default:
            break;
        }
        std::vector<Values> given;
        for (const Node* argument : arguments) {
            given.push_back(valuesOfArgument(argument));
        }
        Values result = resultOf(node, *send, object, given);
        if (send->answers != nullptr) {
            result = object;
        }
        result.merge(handled);
        return result;
    }

    Values resultOf(const Node* node, const SendInfo& send, const Values& object, const std::vector<Values>& given)
    {
        const auto all = [&](Values result) {
            for (const Values& each : given) {
                result.insert(each.begin(), each.end());
            }
            return result;
        };
        switch (send.kind) {
        case SendKind::fieldGet:
            return fieldOf(node, object, send.field);
        case SendKind::fieldSet:
            store(node, object, send.field, all({}));
            return {};
        case SendKind::constructObject: {
            const Values result = made(node);
            for (size_t i = 0; i < given.size() && i < send.fields.size(); ++i) {
                if (isStrong(send.fields[i])) {
                    hold(result, given[i]);
                }
            }
            return result;
        }
        case SendKind::containerAdd:
        case SendKind::containerAtPut:
            hold(object, all({}));
            return {};
        case SendKind::containerAt:
        case SendKind::arrayFirst:
        case SendKind::arrayLast:
            return made(node, object);
        case SendKind::containerAtIfAbsent: {
            Values result = made(node, object);
            result.merge(all({}));
            return result;
        }
        case SendKind::optionalOr:
            return all(object);
        case SendKind::inlineIf:
        case SendKind::inlineIfNil:
        case SendKind::lockOperation:
            return all({});
        case SendKind::directMethodCall:
        case SendKind::vtableCall:
        case SendKind::dynamicSend:
        case SendKind::superCall:
        case SendKind::extensionCall:
            return resultOfMessage(node, send, object, given);
        default:
            return made(node);
        }
    }

    // Looking through every message for them is slow, and many sends have the same ones.
    const std::vector<const MessageInfo*>& targetsOf(const SendInfo& send)
    {
        auto [found, isNew] = targets_.try_emplace({send.target, send.classInfo, send.kind});
        if (isNew) {
            found->second = implementationsOf(model_, send);
        }
        return found->second;
    }

    Values resultOfMessage(const Node* node, const SendInfo& send, const Values& object, const std::vector<Values>& given)
    {
        Values result = made(node);
        // A task holds what it's given, and lets go of it when it has run.
        if (send.target == nullptr || send.target->isAsync || send.target->isDeferred) {
            return result;
        }
        const bool isGetter = given.empty() && canHold(send.resultType);
        const bool givesHolder = std::any_of(given.begin(), given.end(), [](const Values& each) { return !each.empty(); });
        if (!isGetter && !givesHolder) {
            return result;
        }
        for (const MessageInfo* target : targetsOf(send)) {
            if (isGetter && target->accessorField != nullptr) {
                result.merge(fieldOf(node, object, target->accessorField));
            }
            for (size_t i = 0; i < given.size() && i < target->paramHeld.size(); ++i) {
                if (!target->paramHeld[i]) {
                    continue;
                }
                if (target->accessorField != nullptr) {
                    store(node, object, target->accessorField, given[i]);
                }
                else {
                    hold(object, given[i]);
                }
            }
        }
        return result;
    }

    // ---- statements

    void walkStatements(const std::vector<Node*>& statements)
    {
        for (const Node* statement : statements) {
            walkStatement(statement);
        }
    }

    void walkStatement(const Node* statement)
    {
        if (statement == nullptr) {
            return;
        }
        switch (statement->kind) {
        case NodeKind::variableDecl:
            assign(model_.localOf(statement), valuesOf(static_cast<const VariableDecl*>(statement)->initializer));
            if (model_.defaultObjects.count(statement->id) != 0) {
                assign(model_.localOf(statement), made(statement));
            }
            return;
        case NodeKind::assignment: {
            auto assignment = static_cast<const Assignment*>(statement);
            const Node* target = assignment->target;
            const Values values = valuesOf(assignment->value);
            if (auto field = model_.selfFieldRefs.find(target->id); field != model_.selfFieldRefs.end()) {
                store(target, {self_}, field->second, values);
            }
            else if (auto access = nodeCast<FieldAccess>(target)) {
                const Values objects = valuesOf(access->receiver);
                if (auto accessed = model_.fieldRefs.find(access->id); accessed != model_.fieldRefs.end()) {
                    store(target, objects, accessed->second, values);
                }
            }
            else {
                assign(model_.localOf(target), values);
            }
            return;
        }
        case NodeKind::expressionStmt:
            valuesOf(static_cast<const ExpressionStmt*>(statement)->expression);
            return;
        case NodeKind::destructuring:
            valuesOf(static_cast<const Destructuring*>(statement)->value);
            return;
        case NodeKind::returnStmt:
            for (const Node* value : static_cast<const ReturnStmt*>(statement)->values) {
                Values values = valuesOf(value);
                if (!returns_.empty()) {
                    returns_.back()->merge(values);
                }
            }
            return;
        case NodeKind::failStmt:
            valuesOf(static_cast<const FailStmt*>(statement)->error());
            return;
        case NodeKind::errorSection:
            valuesOfInlined(static_cast<const ErrorSection*>(statement)->block, false);
            return;
        case NodeKind::deferStmt:
            valuesOfInlined(static_cast<const DeferStmt*>(statement)->block, false);
            return;
        case NodeKind::contractSection:
            valuesOfInlined(static_cast<const ContractSection*>(statement)->block, false);
            return;
        case NodeKind::ifStmt: {
            auto branch = static_cast<const IfStmt*>(statement);
            valuesOf(branch->condition);
            walkStatement(branch->thenBody);
            walkStatement(branch->elseBody);
            return;
        }
        case NodeKind::whileStmt:
            valuesOf(static_cast<const WhileStmt*>(statement)->condition);
            walkStatement(static_cast<const WhileStmt*>(statement)->body);
            return;
        case NodeKind::loopStmt:
            walkStatement(static_cast<const LoopStmt*>(statement)->body);
            return;
        case NodeKind::forStmt: {
            auto loop = static_cast<const ForStmt*>(statement);
            const Values iterable = valuesOf(loop->iterable);
            if (auto forDo = model_.forDoLoops.find(loop->id); forDo != model_.forDoLoops.end()) {
                assign(forDo->second->subject, iterable);
                valuesOf(forDo->second->send);
                return;
            }
            assign(model_.localOf(loop), made(loop, iterable));
            walkStatement(loop->body);
            return;
        }
        case NodeKind::caseStmt: {
            auto cases = static_cast<const CaseStmt*>(statement);
            const Values subject = valuesOf(cases->subject);
            for (const Node* each : cases->entries) {
                if (auto entry = nodeCast<CaseEntry>(each)) {
                    bindParams(entry->body, subject);
                    valuesOfInlined(entry->body, false);
                }
            }
            walkStatement(cases->elseBody);
            return;
        }
        case NodeKind::statementGroup:
            if (model_.compileTimeNodes.count(statement->id) == 0) {
                walkStatements(static_cast<const StatementGroup*>(statement)->statements);
            }
            return;
        default:
            return;
        }
    }

    // ---- the warning

    void report()
    {
        std::vector<std::pair<const BlockInfo*, const FieldInfo*>> found;
        for (const auto& [value, from] : reachedFromSelf()) {
            const Holder& holder = holders_[value];
            if (holder.block != nullptr && holder.holds.count(self_) != 0) {
                found.emplace_back(holder.block, holders_[from].field);
            }
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first->node->range.begin < b.first->node->range.begin; });
        names_.clear();
        std::vector<const Node*> fixed;
        for (const auto& [block, field] : found) {
            const bool isNested = std::any_of(found.begin(), found.end(), [&, inner = block](const auto& other) {
                return other.first != inner && isInside(inner->node, other.first->node);
            });
            std::string message = "this block holds 'self'";
            if (const LocalInfo* through = alias(block)) {
                message += " (as '" + through->name + "')";
            }
            message += ", and 'self' holds the block";
            if (field != nullptr) {
                message += " through its field '" + field->name + "'";
            }
            message += ", so neither is ever freed; declare '@[weak] me := self;' before the block and use 'me' in it";
            diagnostics_.warning(block->node->range, "sema.blockHoldsSelf", message, isNested ? std::vector<FixIt>{} : fixFor(block));
        }
    }

    // Another variable that names `self`, when the block holds it through that.
    const LocalInfo* alias(const BlockInfo* block)
    {
        const LocalInfo* found = nullptr;
        for (const LocalInfo* captured : block->captures) {
            if (captured == message_->self) {
                return nullptr;
            }
            if (found == nullptr && captured->ownership == Ownership::strong && valuesOf(captured).count(self_) != 0) {
                found = captured;
            }
        }
        return found;
    }

    // A name that nothing in the message or its class has.
    std::string freeName(const std::string& wanted)
    {
        const std::string_view code = text_.substr(message_->decl->range.begin, message_->decl->range.end - message_->decl->range.begin);
        for (int n = 1;; ++n) {
            const std::string name = n == 1 ? wanted : wanted + std::to_string(n);
            if (!hasWord(code, name) && message_->owner->field(name) == nullptr && names_.insert(name).second) {
                return name;
            }
        }
    }

    std::string indentAt(uint32_t at) const
    {
        size_t line = at;
        while (line > 0 && text_[line - 1] != '\n') {
            --line;
        }
        const std::string_view before = text_.substr(line, at - line);
        // Not the first on its line: what goes before it stays on the line too.
        if (before.find_first_not_of(" \t") != std::string_view::npos) {
            return " ";
        }
        return (text_.find("\r\n") != std::string_view::npos ? "\r\n" : "\n") + std::string(before);
    }

    // Gives the block a weak reference, and lets it do nothing once the object has gone:
    //     @[weak] me := self;
    //     onPress := { owner := me; if owner = nil { return; } … };
    // Only when that's all it takes: a block that answers something needs a value to answer then.
    std::vector<FixIt> fixFor(const BlockInfo* block)
    {
        if (text_.empty() || message_->owner == nullptr || block->type == nullptr || canonical(block->type)->result == nullptr ||
            canonical(canonical(block->type)->result)->kind != TypeKind::voidType) {
            return {};
        }
        for (const LocalInfo* captured : block->captures) {
            if (captured != message_->self && captured->ownership == Ownership::strong && valuesOf(captured).count(self_) != 0) {
                return {};
            }
        }
        const Node* statement = block->node;
        while (statement->parent != nullptr && statement->parent->kind != NodeKind::statementGroup && statement->parent->kind != NodeKind::blockLiteral) {
            // An arm is an expression, with no room for a declaration.
            if (statement->parent->kind == NodeKind::caseEntry || statement->parent->kind == NodeKind::ifExpr || statement->parent->kind == NodeKind::messageDecl) {
                return {};
            }
            statement = statement->parent;
        }
        if (statement->parent == nullptr || !statement->attributes.empty()) {
            return {};
        }
        const Node* list = statement->parent;
        if (list->parent != nullptr && list->parent->kind == NodeKind::caseEntry && list->parent->parent != nullptr &&
            list->parent->parent->parent != nullptr && list->parent->parent->parent->kind == NodeKind::caseExpr) {
            return {};
        }

        std::vector<const Node*> uses;
        std::vector<const Node*> pending{block->node};
        while (!pending.empty()) {
            const Node* node = pending.back();
            pending.pop_back();
            for (const ChildRef& child : childrenOf(node)) {
                if (child.node != nullptr) {
                    pending.push_back(child.node);
                }
            }
            auto field = model_.selfFieldRefs.find(node->id);
            const bool isField = field != model_.selfFieldRefs.end() && field->second->threadLocal == nullptr;
            // `owner size.width` would read as `owner (size.width)`.
            if (node->kind == NodeKind::superExpr || (isField && node->parent != nullptr && node->parent->kind == NodeKind::fieldAccess)) {
                return {};
            }
            if (isField || node->kind == NodeKind::selfExpr) {
                // In a block that is a value, `owner` would be optional again.
                for (const Node* around = node->parent; around != block->node; around = around->parent) {
                    const BlockInfo* inner = around->kind == NodeKind::blockLiteral ? model_.blockOf(around) : nullptr;
                    if (inner != nullptr && !inner->inlined) {
                        return {};
                    }
                }
                uses.push_back(node);
            }
        }
        if (uses.empty() || block->node->statements.empty()) {
            return {};
        }
        std::sort(uses.begin(), uses.end(), [](const Node* a, const Node* b) { return a->range.begin < b->range.begin; });

        const std::string weak = freeName("me");
        const std::string owner = freeName("owner");
        const uint32_t before = statement->range.begin;
        const uint32_t start = block->node->statements.front()->range.begin;
        const std::string line = indentAt(start);
        std::vector<FixIt> fixes;
        fixes.push_back({{before, before}, "@[weak] " + weak + " := self;" + indentAt(before)});
        fixes.push_back({{start, start}, owner + " := " + weak + ";" + line + "if " + owner + " = nil { return; }" + line});
        for (const Node* use : uses) {
            if (use->kind == NodeKind::selfExpr) {
                fixes.push_back({{use->range.begin, use->range.end}, owner});
            }
            else {
                fixes.push_back({{use->range.begin, use->range.begin}, owner + " "});
            }
        }
        return fixes;
    }

    SemanticModel& model_;
    DiagnosticEngine& diagnostics_;
    std::string_view text_;
    const bool isBlockCheck_;
    const MessageInfo* message_ = nullptr;
    std::map<std::tuple<const MessageInfo*, const ClassInfo*, SendKind>, std::vector<const MessageInfo*>> targets_;
    std::vector<Holder> holders_;
    std::map<const void*, int> byKey_;
    std::map<const LocalInfo*, Values> aliases_;
    int self_ = 0;
    bool isChanged_ = false;
    // Where the `return` of each block around the code goes; none in the message itself.
    std::vector<Values*> returns_;
    // Names the fixes of this message have taken.
    std::set<std::string> names_;
};

}

void findKeptBlocks(SemanticModel& model, DiagnosticEngine& diagnostics, std::string_view text, bool isBlockCheck)
{
    KeptBlocks(model, diagnostics, text, isBlockCheck).run();
}

}
