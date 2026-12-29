// The core: the scalar types' messages, declared in src/core/scalar.bob, which every analysis reads first
// (docs/semantics.md, "The core"). A send the core declares as an intrinsic becomes the SendKind it names.

#include "core.h"

#include "analyzerInternal.h"

#include <algorithm>
#include <iterator>

namespace bob::sema {

namespace {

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

    {"int.hash", SendKind::hashValue, nullptr}, {"bool.hash", SendKind::hashValue, nullptr}, {"char.hash", SendKind::hashValue, nullptr},
};

// Parsed once for the whole process: every analysis reads the same tree. Its bodies hold no `for` or `fail`, the statements
// the analyzer rewrites in place.
struct ParsedCore {
    parser::ParsedUnit parsed;
    bool isValid = false;
};

const ParsedCore& parsedCore()
{
    static const ParsedCore core = [] {
        ParsedCore result;
        DiagnosticEngine diagnostics;
        // Imported interfaces number their nodes from 1 << 24 up.
        result.parsed = parser::parseSource(coreSource(), diagnostics, ast::NodeId{0xFF} << 24);
        result.isValid = diagnostics.errorCount() == 0 && result.parsed.unit != nullptr;
        return result;
    }();
    return core;
}

}

const SourceFile& coreFile()
{
    static const SourceFile file("bob:core/scalar.bob", std::string(coreSource()));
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
    unitModule_ = savedModule;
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
