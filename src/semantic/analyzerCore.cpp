// The core: the scalar types' messages, declared in src/core/scalar.bob, which every analysis reads first
// (docs/semantics.md, "The core"). A send the core declares as an intrinsic becomes the SendKind it names.
// src/core/containers.bob has generic blocks, which are filled in as an imported module's are.

#include "core.h"

#include "analyzerInternal.h"

#include <algorithm>
#include <iterator>
#include <set>

namespace bob::sema {

namespace {

const std::string hiddenPrefix = "core.";

constexpr Intrinsic intrinsics[] = {
    {"int.add", SendKind::arithmetic, "+"},  {"int.sub", SendKind::arithmetic, "-"},  {"int.mul", SendKind::arithmetic, "*"},
    {"int.div", SendKind::arithmetic, "/"},  {"int.rem", SendKind::arithmetic, "%"},  {"int.and", SendKind::bitwise, "and"},
    {"int.or", SendKind::bitwise, "or"},     {"int.xor", SendKind::bitwise, "xor"},   {"int.shl", SendKind::shift, "shl"},
    {"int.shr", SendKind::shift, "shr"},     {"int.eq", SendKind::comparison, "="},   {"int.ne", SendKind::comparison, "<>"},
    {"int.lt", SendKind::comparison, "<"},   {"int.le", SendKind::comparison, "<="},  {"int.gt", SendKind::comparison, ">"},
    {"int.ge", SendKind::comparison, ">="},

    {"int.negate", SendKind::negate, nullptr},              {"int.abs", SendKind::absolute, nullptr},
    {"int.wrapAdd", SendKind::wrapArithmetic, "+"},         {"int.wrapSub", SendKind::wrapArithmetic, "-"},
    {"int.wrapMul", SendKind::wrapArithmetic, "*"},         {"int.satAdd", SendKind::saturateArithmetic, "+"},
    {"int.satSub", SendKind::saturateArithmetic, "-"},      {"int.satMul", SendKind::saturateArithmetic, "*"},
    {"int.incr", SendKind::step, "+"},                      {"int.decr", SendKind::step, "-"},
    {"int.nanoseconds", SendKind::taskOperation, nullptr},  {"int.microseconds", SendKind::taskOperation, nullptr},
    {"int.milliseconds", SendKind::taskOperation, nullptr}, {"int.seconds", SendKind::taskOperation, nullptr},

    {"number.convert", SendKind::conversion, nullptr},

    {"real.add", SendKind::arithmetic, "+"}, {"real.sub", SendKind::arithmetic, "-"}, {"real.mul", SendKind::arithmetic, "*"},
    {"real.div", SendKind::arithmetic, "/"}, {"real.eq", SendKind::comparison, "="},  {"real.ne", SendKind::comparison, "<>"},
    {"real.lt", SendKind::comparison, "<"},  {"real.le", SendKind::comparison, "<="}, {"real.gt", SendKind::comparison, ">"},
    {"real.ge", SendKind::comparison, ">="}, {"real.negate", SendKind::negate, nullptr}, {"real.abs", SendKind::absolute, nullptr},
    {"real.sqrt", SendKind::squareRoot, nullptr}, {"real.incr", SendKind::step, "+"}, {"real.decr", SendKind::step, "-"},

    {"bool.and", SendKind::logicalAnd, "and"}, {"bool.or", SendKind::logicalOr, "or"}, {"bool.xor", SendKind::bitwise, "xor"},
    {"bool.eq", SendKind::comparison, "="},    {"bool.ne", SendKind::comparison, "<>"},

    {"char.fromValue", SendKind::charFromValue, nullptr}, {"char.value", SendKind::charValue, nullptr},
    {"char.asString", SendKind::stringFromChar, nullptr}, {"char.eq", SendKind::comparison, "="},
    {"char.ne", SendKind::comparison, "<>"}, {"char.lt", SendKind::comparison, "<"},  {"char.le", SendKind::comparison, "<="},
    {"char.gt", SendKind::comparison, ">"},  {"char.ge", SendKind::comparison, ">="},

    {"array.detach", SendKind::arrayDetach, nullptr}, {"array.reattach", SendKind::arrayReattach, nullptr},
    {"array.elements", SendKind::arrayElements, nullptr},

    {"int.hash", SendKind::hashValue, nullptr}, {"bool.hash", SendKind::hashValue, nullptr}, {"char.hash", SendKind::hashValue, nullptr},
};

// Parsed once for the whole process: every analysis reads the same tree. Its bodies hold no `for` or `fail`, the statements
// the analyzer rewrites in place.
struct ParsedCore {
    parser::ParsedUnit parsed;
    bool isValid = false;
};

ParsedCore parseCore(std::string_view source, ast::NodeId firstId)
{
    ParsedCore result;
    DiagnosticEngine diagnostics;
    result.parsed = parser::parseSource(source, diagnostics, firstId);
    result.isValid = diagnostics.errorCount() == 0 && result.parsed.unit != nullptr;
    return result;
}

const ParsedCore& parsedCore()
{
    // Imported interfaces number their nodes from 1 << 24 up.
    static const ParsedCore core = parseCore(coreSource(), ast::NodeId{0xFF} << 24);
    return core;
}

// No program can write such a selector, so what `implementation` declares can neither be sent from one nor be in its way.
void hideImplementation(ast::Unit* unit)
{
    std::vector<std::pair<ast::Node*, bool>> nodes{{unit, false}};
    std::vector<std::string*> sent;
    std::set<std::string> declared;
    while (!nodes.empty()) {
        const auto [node, isInside] = nodes.back();
        nodes.pop_back();
        const auto section = ast::nodeCast<ast::UnitSection>(node);
        const bool isHidden = isInside || (section != nullptr && !section->isInterface);
        if (auto message = ast::nodeCast<ast::MessageDecl>(node); message != nullptr && isHidden && message->parent->kind == ast::NodeKind::extendsDecl) {
            declared.insert(message->selector);
            sent.push_back(&const_cast<ast::MessageDecl*>(message)->selector);
        }
        else if (auto send = ast::nodeCast<ast::KeywordSend>(node)) {
            sent.push_back(&const_cast<ast::KeywordSend*>(send)->selector);
        }
        else if (auto unary = ast::nodeCast<ast::UnarySend>(node)) {
            sent.push_back(&const_cast<ast::UnarySend*>(unary)->selector);
        }
        for (const ast::ChildRef& child : ast::childrenOf(node)) {
            nodes.push_back({const_cast<ast::Node*>(child.node), isHidden});
        }
    }
    for (std::string* selector : sent) {
        if (declared.count(*selector) != 0) {
            *selector = hiddenPrefix + *selector;
        }
    }
}

const ParsedCore& parsedContainers()
{
    static const ParsedCore containers = [] {
        ParsedCore result = parseCore(containersSource(), (ast::NodeId{0xFF} << 24) + (ast::NodeId{1} << 23));
        if (result.isValid) {
            hideImplementation(const_cast<ast::Unit*>(result.parsed.unit));
        }
        return result;
    }();
    return containers;
}

}

const SourceFile& coreFile()
{
    static const SourceFile file("bob:core/scalar.bob", std::string(coreSource()));
    return file;
}

const SourceFile& containersFile()
{
    static const SourceFile file("bob:core/containers.bob", std::string(containersSource()));
    return file;
}

const Intrinsic* intrinsicNamed(std::string_view name)
{
    const auto found = std::find_if(std::begin(intrinsics), std::end(intrinsics), [&](const Intrinsic& each) { return name == each.name; });
    return found != std::end(intrinsics) ? found : nullptr;
}

}

namespace bob::sema::detail {

void Analyzer::loadCore(const Unit* user)
{
    auto core = std::make_unique<CoreInfo>();
    ModuleInfo& module = core->module;
    module.name = "core.scalar";
    module.program.name = module.name;
    module.interfacePath = coreFile().path();
    const auto problem = [&](const std::string& what) { error(user->nameRange, "sema.badCore", "bob's own core is broken: " + what); };
    if (!parsedCore().isValid) {
        problem("it has syntax errors");
        return;
    }
    const Unit* unit = parsedCore().parsed.unit;
    module.version = unit->version;
    core->unit = unit;
    model_.core = std::move(core);

    ModuleInfo* const savedModule = unitModule_;
    unitModule_ = &module;
    for (const UnitItem& item : unitItems(unit)) {
        const auto extension = nodeCast<ExtendsDecl>(item.node);
        const auto target = extension != nullptr ? nodeCast<TypeName>(extension->target) : nullptr;
        const Type* type = target != nullptr ? types_.builtin(target->name) : nullptr;
        if (type == nullptr) {
            problem("it holds something other than 'extends' of a built-in type");
            continue;
        }
        for (const Node* member : extension->members) {
            if (auto message = nodeCast<MessageDecl>(member)) {
                if (!declareCoreMessage(type, message)) {
                    problem("'" + type->name + "' '" + message->selector + "' can't be declared");
                }
            }
        }
    }
    if (!loadContainers()) {
        problem("'" + containersFile().path() + "' has something other than generic blocks, or syntax errors");
    }
    unitModule_ = savedModule;
}

bool Analyzer::loadContainers()
{
    if (!parsedContainers().isValid) {
        return false;
    }
    CoreInfo& core = *model_.core;
    ModuleInfo& module = core.containers;
    module.name = "core.containers";
    module.program.name = module.name;
    module.interfacePath = containersFile().path();
    module.file = std::make_unique<SourceFile>(containersFile());
    core.containersUnit = parsedContainers().parsed.unit;
    unitModule_ = &module;
    LookupScope scope(*this, Origin{&module, false, ""});
    const bool exporting = exporting_;
    bool isValid = true;
    for (const UnitItem& item : unitItems(core.containersUnit)) {
        auto block = nodeCast<GenericDecl>(item.node);
        if (block == nullptr) {
            isValid = false;
            continue;
        }
        exporting_ = item.inInterface;
        declareGeneric(block);
    }
    exporting_ = exporting;
    for (const auto& extension : genericExtensions_) {
        findFilledBlanks(extension->decl->target, *extension, extension->inTarget);
        auto target = nodeCast<TypeMessage>(extension->decl->target);
        auto name = target != nullptr ? nodeCast<TypeName>(target->receiver) : nullptr;
        if (name == nullptr || (name->name != "array" && name->name != "slice")) {
            isValid = false;
            continue;
        }
        const TypeKind kind = name->name == "slice" ? TypeKind::slice : target->selector == "of:by:" ? TypeKind::fixedArray : TypeKind::array;
        for (const Node* member : extension->decl->members) {
            if (auto message = nodeCast<MessageDecl>(member); message != nullptr && message->selector.rfind(hiddenPrefix, 0) != 0) {
                core.offered.push_back({kind, message});
            }
        }
    }
    coreExtensions_ = genericExtensions_.size();
    return isValid;
}

bool Analyzer::declareCoreMessage(const Type* type, const MessageDecl* decl)
{
    CoreInfo& core = *model_.core;
    auto message = std::make_unique<MessageInfo>();
    message->intrinsic = intrinsicNamed(stringAttribute(decl, "intrinsic"));
    message->selector = decl->selector;
    message->decl = decl;
    message->imported = decl->body == nullptr;
    message->isInstance = !hasAttribute(decl, "static");
    message->isMutating = hasAttribute(decl, "mutating");
    message->origin = currentOrigin();
    message->returnType = decl->returnType != nullptr ? resolveType(decl->returnType) : types_.voidType();
    ExtensionInfo& declared = core.types[type];
    declared.type = type;
    message->extension = &declared;
    bool isValid = (message->intrinsic != nullptr) == (decl->body == nullptr) && message->returnType != types_.error();
    if (decl->body != nullptr) {
        message->symbolName = "bob.core.scalar.ext." + type->name + "." + selectorSymbol(decl->selector);
        auto self = std::make_unique<LocalInfo>();
        self->name = "self";
        self->type = type;
        self->isParameter = true;
        self->readOnly = true;
        message->self = self.get();
        message->locals.push_back(self.get());
        core.locals.push_back(std::move(self));
    }
    for (const Node* node : decl->params) {
        auto param = static_cast<const MessageParam*>(node);
        auto local = std::make_unique<LocalInfo>();
        local->name = param->name;
        local->type = resolveType(param->type);
        local->decl = param;
        local->nameRange = param->nameRange;
        local->isParameter = true;
        local->readOnly = true;
        isValid = isValid && local->type != types_.error();
        message->params.push_back(local.get());
        message->locals.push_back(local.get());
        core.locals.push_back(std::move(local));
    }
    auto& table = message->isInstance ? declared.methods : declared.classMethods;
    isValid = table.emplace(message->selector, message.get()).second && isValid;
    declared.messageList.push_back(message.get());
    core.owned.push_back(std::move(message));
    return isValid;
}

// `type`: the receiver's, once it has been brought to what the message takes. Null when the core doesn't declare `selector`.
const Type* Analyzer::checkCoreSend(const Node* send, const Type* type, const std::string& selector, bool classSide)
{
    MessageInfo* message = const_cast<MessageInfo*>(model_.coreMessage(type, selector, classSide));
    if (message == nullptr) {
        return nullptr;
    }
    // A subrange has become its base type here, which understands more.
    if (message->decl->messageKind == ast::MessageKind::unary && coreResult(model_.typeOf(sendReceiver(send)), message) == nullptr) {
        return nullptr;
    }
    const Intrinsic* intrinsic = message->intrinsic;
    const Type* result = coreResult(type, message);
    if (intrinsic != nullptr) {
        addSend(send, intrinsic->kind, intrinsic->op != nullptr ? intrinsic->op : selector, type, result);
    }
    else {
        ensureChecked(message);
        addSend(send, SendKind::coreCall, selector, type, result);
    }
    model_.sends[send->id].core = message;
    return result;
}

const Type* Analyzer::checkCoreOperator(const BinarySend* send, const Type* type)
{
    if (const Type* result = checkCoreSend(send, type, send->selector)) {
        return result;
    }
    error(send->selectorRange, "sema.unknownMessage", "'" + typeName(type) + "' doesn't understand '" + send->selector + "'");
    return types_.error();
}

}
