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
};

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
    DiagnosticEngine parseDiagnostics;
    // Imported interfaces number their nodes from 1 << 24 up.
    module.parsed = std::make_unique<parser::ParsedUnit>(parser::parseSource(coreSource(), parseDiagnostics, ast::NodeId{0xFF} << 24));
    const Unit* unit = module.parsed->unit;
    const auto problem = [&](const std::string& what) { error(user->nameRange, "sema.badCore", "bob's own core is broken: " + what); };
    if (parseDiagnostics.errorCount() > 0 || unit == nullptr) {
        problem("it has syntax errors");
        return;
    }
    module.version = unit->version;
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
    message->imported = true;
    message->isInstance = true;
    message->origin = currentOrigin();
    message->returnType = resolveType(decl->returnType);
    bool isValid = message->intrinsic != nullptr && message->returnType != types_.error();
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
        core.locals.push_back(std::move(local));
    }
    isValid = core.messages[type].emplace(message->selector, message.get()).second && isValid;
    core.owned.push_back(std::move(message));
    return isValid;
}

// `type`: what both operands of `selector` were converted to.
const Type* Analyzer::checkCoreOperator(const BinarySend* send, const Type* type)
{
    const MessageInfo* message = model_.coreMessage(type, send->selector);
    if (message == nullptr || message->intrinsic == nullptr) {
        error(send->selectorRange, "sema.unknownMessage", "'" + typeName(type) + "' doesn't understand '" + send->selector + "'");
        return types_.error();
    }
    // Declared for the type itself, it answers a distinct type's own.
    const Type* result = message->returnType == baseNumber(type) ? type : message->returnType;
    addSend(send, message->intrinsic->kind, message->intrinsic->op, type, result);
    model_.sends[send->id].core = message;
    return result;
}

}
