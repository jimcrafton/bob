// I/O ports and processor instructions (design §6.7): `port of: T` and `Cpu`.
// Port accesses and privileged instructions need an unsafe region; `Cpu pause`,
// `timestamp` and `cpuid:` work in any code, in user mode too.
// Interrupt handlers (design §6.8): `@[interrupt]`, `InterruptFrame`, `interruptEntry:`.
// Freestanding programs (design §6.4): `extends Platform` hooks and the entry export.

#include "analyzerInternal.h"

#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace bob::sema::detail {

namespace {

const char* const hardwareWhy = "talks to hardware directly";
const char* const privilegedWhy = "runs a privileged processor instruction";

bool isPortData(const Type* type)
{
    type = canonical(type);
    return isInteger(type) && !type->isSigned && type->bits <= 32 && type->distinctOf == nullptr;
}

// Argument codes: 'w' uint16, 'd' uint32, 'q' uint64. Results: 'v' none, 'q' uint64, 'c' CpuidResult.
struct CpuMessage {
    const char* selector;
    bool privileged;
    const char* arguments;
    char result;
};

const CpuMessage cpuMessages[] = {
    {"disableInterrupts", true, "", 'v'},
    {"enableInterrupts", true, "", 'v'},
    {"halt", true, "", 'v'},
    {"pause", false, "", 'v'},
    {"timestamp", false, "", 'q'},
    {"cr0", true, "", 'q'},
    {"cr2", true, "", 'q'},
    {"cr3", true, "", 'q'},
    {"cr4", true, "", 'q'},
    {"cr0:", true, "q", 'v'},
    {"cr3:", true, "q", 'v'},
    {"cr4:", true, "q", 'v'},
    {"readMsr:", true, "d", 'q'},
    {"writeMsr:value:", true, "dq", 'v'},
    {"invalidatePage:", true, "q", 'v'},
    {"loadGdt:limit:", true, "qw", 'v'},
    {"loadIdt:limit:", true, "qw", 'v'},
    {"cpuid:", false, "d", 'c'},
    {"cpuid:subleaf:", false, "dd", 'c'},
    {"codeSegment", false, "", 'q'},
};

// Exceptions 0-31 for which the CPU pushes an error code (Intel SDM vol. 3A, table 6-1).
bool pushesErrorCode(int vector)
{
    switch (vector) {
    case 8:
    case 10:
    case 11:
    case 12:
    case 13:
    case 14:
    case 17:
    case 21:
    case 29:
    case 30:
        return true;
    default:
        return false;
    }
}

struct InterruptViolation {
    const Node* site = nullptr;
    std::string what;
    // The messages called on the way from the handler to `site`, outermost first.
    std::vector<std::string> path;
    // Waiting for a @[shareable] object's turn rather than allocating.
    bool waits = false;
};

const char* refCountedKind(const Type* type)
{
    type = canonical(type);
    if (isOptional(type)) {
        return refCountedKind(type->inner);
    }
    if (isClass(type)) {
        return "uses a class instance";
    }
    if (isString(type) || isStringView(type)) {
        return "makes a string";
    }
    if (isDynamicContainer(type)) {
        return "uses a container";
    }
    if (isBlock(type)) {
        return "uses a block value";
    }
    if (type != nullptr && type->kind == TypeKind::fixedArray) {
        return refCountedKind(type->inner);
    }
    return "uses a reference-counted value";
}

// The handler runs with the interrupted code stopped at any instruction, possibly
// inside the allocator or a retain/release, neither of which is reentrant.
class InterruptChecker {
public:
    explicit InterruptChecker(const SemanticModel& model) : model_(model) {}

    std::optional<InterruptViolation> message(const MessageInfo* message)
    {
        auto found = done_.find(message);
        if (found != done_.end()) {
            return found->second;
        }
        if (!active_.insert(message).second || message->externImport) {
            return std::nullopt;
        }
        std::optional<InterruptViolation> result;
        // A plain field or a wait says what to change; report it before the
        // reference-counted local it usually comes with.
        if (message->decl != nullptr && message->decl->body != nullptr) {
            result = sharing(message->decl->body);
        }
        for (const LocalInfo* local : message->locals) {
            if (result) {
                break;
            }
            if (local->decl != nullptr && needsCleanup(local->type)) {
                result = InterruptViolation{local->decl, refCountedKind(local->type), {}};
            }
        }
        if (!result && message->decl != nullptr && message->decl->body != nullptr) {
            result = node(message->decl->body);
        }
        active_.erase(message);
        done_[message] = result;
        return result;
    }

private:
    std::optional<InterruptViolation> node(const Node* node)
    {
        if (node == nullptr) {
            return std::nullopt;
        }
        if (auto violation = here(node)) {
            return violation;
        }
        for (const ChildRef& child : childrenOf(node)) {
            if (auto violation = this->node(child.node)) {
                return violation;
            }
        }
        return std::nullopt;
    }

    // A field the node names: a bare name, `o.f`, or an accessor send.
    const FieldInfo* fieldAt(const Node* node) const
    {
        auto self = model_.selfFieldRefs.find(node->id);
        if (self != model_.selfFieldRefs.end()) {
            return self->second;
        }
        auto access = model_.fieldRefs.find(node->id);
        if (access != model_.fieldRefs.end()) {
            return access->second;
        }
        auto send = model_.sends.find(node->id);
        if (send != model_.sends.end() && (send->second.kind == SendKind::fieldGet || send->second.kind == SendKind::fieldSet)) {
            return send->second.field;
        }
        return nullptr;
    }

    // Plain fields of self and waiting sends, in this message only (design §6.8 decision 8).
    std::optional<InterruptViolation> sharing(const Node* node)
    {
        if (node == nullptr) {
            return std::nullopt;
        }
        auto send = model_.sends.find(node->id);
        if (send != model_.sends.end() && send->second.kind == SendKind::lockOperation &&
            (send->second.op.rfind("mutex ", 0) == 0 || send->second.op.rfind("semaphore ", 0) == 0)) {
            return InterruptViolation{node, "waits for a lock or a Semaphore, which the interrupted code may hold", {}, true};
        }
        const FieldInfo* field = fieldAt(node);
        if (field != nullptr && field->owner != nullptr && !field->isAtomic && !field->isSpinLock) {
            if (field->isMutex) {
                return InterruptViolation{node, "uses @[mutex] '" + field->name + "', whose lock the interrupted code may hold; make it @[spinLock]", {}, true};
            }
            return InterruptViolation{node, "uses the field '" + field->name +
                                                "', which the interrupted code may be in the middle of changing; make it @[atomic] or @[spinLock]",
                                      {}};
        }
        for (const ChildRef& child : childrenOf(node)) {
            if (auto violation = sharing(child.node)) {
                return violation;
            }
        }
        return std::nullopt;
    }

    std::optional<InterruptViolation> here(const Node* node)
    {
        // The object a handler is bound to is pinned: using it needs no retain.
        if (node->kind == NodeKind::selfExpr) {
            return std::nullopt;
        }
        auto block = model_.blocks.find(node->id);
        if (block != model_.blocks.end()) {
            const BlockInfo* info = block->second;
            if (!info->inlined && model_.cFunctionBlocks.count(info) == 0) {
                return InterruptViolation{node, "makes a closure", {}};
            }
            for (const LocalInfo* local : info->locals) {
                if (local->decl != nullptr && needsCleanup(local->type)) {
                    return InterruptViolation{local->decl, refCountedKind(local->type), {}};
                }
            }
        }
        if (model_.defaultObjects.count(node->id) != 0) {
            return InterruptViolation{node, "creates an object", {}};
        }
        auto send = model_.sends.find(node->id);
        if (send != model_.sends.end()) {
            if (auto violation = sendViolation(node, send->second)) {
                return violation;
            }
        }
        auto type = model_.expressionTypes.find(node->id);
        if (type != model_.expressionTypes.end() && type->second != nullptr && type->second->kind != TypeKind::meta &&
            needsCleanup(type->second)) {
            return InterruptViolation{node, refCountedKind(type->second), {}};
        }
        return std::nullopt;
    }

    std::optional<InterruptViolation> sendViolation(const Node* node, const SendInfo& send)
    {
        if (send.classInfo != nullptr && send.classInfo->isShareable && (send.takesTurn || (send.target != nullptr && send.target->isAsync))) {
            return InterruptViolation{node, "sends to @[shareable] '" + send.classInfo->name + "', whose turn the interrupted thread may hold", {}, true};
        }
        if (send.kind == SendKind::lockOperation) {
            if (send.op.rfind("mutex ", 0) == 0 || send.op.rfind("semaphore ", 0) == 0) {
                return InterruptViolation{node, "waits for a lock or a Semaphore, which the interrupted code may hold", {}, true};
            }
            if (send.op == "interrupts runDeferred") {
                return InterruptViolation{node, "runs deferred work, which belongs in normal code once the interrupt has returned", {}};
            }
            return std::nullopt;
        }
        // Queued, not run: its body runs later in normal code.
        if (send.kind == SendKind::deferredSend) {
            return std::nullopt;
        }
        switch (send.kind) {
        case SendKind::newObject:
        case SendKind::constructObject:
            return InterruptViolation{node, "creates an object", {}};
        case SendKind::vtableCall:
        case SendKind::dynamicSend:
            return InterruptViolation{node, "sends a message dynamically", {}};
        case SendKind::staticCall:
        case SendKind::classStaticCall:
        case SendKind::directMethodCall:
        case SendKind::superCall:
            break;
        default:
            if (send.kind >= SendKind::classOf && send.kind <= SendKind::classNamed) {
                return InterruptViolation{node, "uses reflection", {}};
            }
            return std::nullopt;
        }
        const MessageInfo* target = send.target;
        if (target == nullptr || target->externImport) {
            return std::nullopt;
        }
        if (target->decl == nullptr || target->decl->body == nullptr) {
            return InterruptViolation{node, "calls '" + target->selector + "', whose code is in another module and can't be checked", {}};
        }
        auto violation = message(target);
        if (violation) {
            violation->path.insert(violation->path.begin(), target->selector);
        }
        return violation;
    }

    const SemanticModel& model_;
    std::unordered_map<const MessageInfo*, std::optional<InterruptViolation>> done_;
    std::unordered_set<const MessageInfo*> active_;
};

}

const Type* Analyzer::interruptFrameType()
{
    if (model_.interruptFrameRecord == nullptr) {
        auto record = std::make_unique<RecordInfo>();
        record->name = "InterruptFrame";
        record->type = types_.addRecord(record.get());
        for (const char* name : {"rip", "cs", "rflags", "rsp", "ss"}) {
            FieldInfo field;
            field.name = name;
            field.type = types_.integer(64, false);
            field.index = static_cast<uint32_t>(record->fields.size());
            record->fields.push_back(field);
        }
        record->resolved = true;
        model_.interruptFrameRecord = std::move(record);
    }
    return model_.interruptFrameRecord->type;
}

// `@[interrupt]` / `@[interrupt: n]` (design §6.8).
void Analyzer::applyInterrupt(MessageInfo* message, const MessageDecl* decl)
{
    const Attribute* attribute = nullptr;
    for (const Attribute* candidate : decl->attributes) {
        if (candidate->name == "interrupt") {
            attribute = candidate;
        }
    }
    if (attribute == nullptr) {
        return;
    }
    int vector = -1;
    if (attribute->value != nullptr) {
        auto value = nodeCast<IntegerLiteral>(attribute->value);
        if (value == nullptr || value->negative || value->value > 255) {
            error(attribute, "sema.invalidAttribute", "'@[interrupt: n]' takes the vector, from 0 to 255, such as '@[interrupt: 14]'");
            return;
        }
        vector = static_cast<int>(value->value);
    }
    message->isInterrupt = true;
    message->interruptVector = vector;
    if (message->externC || message->compileTimeOnly) {
        error(attribute, "sema.invalidInterrupt",
              std::string("an interrupt handler can't also be ") + (message->externC ? "a C function" : "compile-time code"));
        return;
    }
    if (decl->body == nullptr && !importing()) {
        return;
    }
    if (message->returnType != types_.voidType()) {
        error(decl->returnType, "sema.invalidInterrupt", "an interrupt handler returns nothing; the stub returns to the interrupted code with iretq");
    }
    bool wantsErrorCode = vector >= 0 && vector < 32 && pushesErrorCode(vector);
    const Type* frame = types_.pointerTo(interruptFrameType(), false);
    std::string shape = wantsErrorCode ? "'msg " + decl->selector.substr(0, decl->selector.find(':')) +
                                             ": frame:[pointer to: InterruptFrame] errorCode:uint64'"
                                       : "'msg " + decl->selector.substr(0, decl->selector.find(':')) + ": frame:[pointer to: InterruptFrame]'";
    std::string why = vector < 0          ? "a plain '@[interrupt]' handler (IRQs and software interrupts) gets no error code"
                      : wantsErrorCode    ? "the CPU pushes an error code for vector " + std::to_string(vector)
                      : vector < 32       ? "the CPU pushes no error code for vector " + std::to_string(vector)
                                          : "vectors from 32 up get no error code";
    size_t expected = wantsErrorCode ? 2 : 1;
    bool valid = message->params.size() == expected && message->params[0]->type == frame &&
                 (expected == 1 || canonical(message->params[1]->type) == types_.integer(64, false));
    if (!valid) {
        error(decl->selectorRange, "sema.invalidInterrupt", "this handler is declared as " + shape + ": " + why);
    }
}

// `Kernel interruptEntry: "pageFault"` (a @[static] handler) or `kb interruptEntry: "irq"`
// (the object's own, design §6.8 decision 8, which binds `kb`): the address of the
// handler's entry stub, for the IDT.
const Type* Analyzer::checkInterruptEntry(const Node* send, const ClassInfo* info, const std::vector<Node*>& arguments, bool onObject)
{
    const Type* result = types_.integer(64, false);
    auto name = nodeCast<StringLiteral>(arguments[0]);
    if (name == nullptr) {
        check(arguments[0], nullptr);
        error(arguments[0], "sema.invalidInterrupt", "'interruptEntry:' takes the handler's name as a string literal, as in 'interruptEntry: \"timer\"'");
        return types_.error();
    }
    check(arguments[0], nullptr);
    const MessageInfo* handler = nullptr;
    std::string known;
    auto consider = [&](const MessageInfo* message) {
        if (!message->isInterrupt) {
            return;
        }
        std::string label = message->selector.substr(0, message->selector.find(':'));
        known += (known.empty() ? "" : ", ") + label;
        if (label == name->value && handler == nullptr) {
            handler = message;
        }
    };
    for (const auto& [selector, message] : info->classMethods) {
        consider(message);
    }
    for (const ClassInfo* level = info; level != nullptr; level = level->superclass) {
        for (const MessageInfo* message : level->methodList) {
            consider(message);
        }
    }
    if (handler == nullptr) {
        error(arguments[0], "sema.unknownInterrupt",
              "'" + info->name + "' has no interrupt handler '" + name->value + "'" +
                  (known.empty() ? "; mark a message '@[interrupt]'" : "; its handlers are " + known));
        return types_.error();
    }
    if (handler->isInstance && !onObject) {
        error(arguments[0], "sema.unboundInterrupt",
              "'" + name->value + "' belongs to a '" + info->name + "' object, which its stub passes as self; bind one: 'device interruptEntry: \"" +
                  name->value + "\"' (or make the handler @[static])");
        return types_.error();
    }
    if (!handler->isInstance && onObject) {
        error(arguments[0], "sema.unboundInterrupt",
              "'" + name->value + "' is a @[static] handler, with no object; its address is '" + info->name + " interruptEntry: \"" + name->value + "\"'");
        return types_.error();
    }
    addSend(send, SendKind::interruptEntry, "interruptEntry:", onObject ? info->type : nullptr, result);
    model_.sends[send->id].target = handler;
    model_.sends[send->id].classInfo = info;
    return result;
}

void Analyzer::checkInterruptHandlers()
{
    InterruptChecker checker(model_);
    for (const auto& message : model_.messages) {
        if (!message->isInterrupt || message->imported) {
            continue;
        }
        auto violation = checker.message(message.get());
        if (!violation) {
            continue;
        }
        std::string chain = message->selector;
        for (const std::string& step : violation->path) {
            chain += " → " + step;
        }
        if (violation->waits) {
            error(violation->site, "sema.interruptCannotWait",
                  "interrupt handler '" + message->selector + "' can't wait for an object: " + chain + " " + violation->what +
                      ", and that thread can't go on until the handler returns");
            continue;
        }
        error(violation->site, "sema.interruptUnsafe",
              "interrupt handler '" + message->selector +
                  "' must not allocate or touch reference counting (an interrupt can arrive in the middle of either): " + chain + " " +
                  violation->what);
    }
}

namespace {

// The hooks a freestanding program may supply (design §6.4). 'a' uint64,
// 'p' pointer to: uint8, 'o' [pointer to: uint8]?, 's' slice of: uint8, 'i' int32, 'n' int64, 'v' nothing.
struct PlatformHook {
    const char* selector;
    const char* params;
    char result;
    const char* declaration;
};

const PlatformHook platformHooks[] = {
    {"allocatePages:", "a", 'o', "msg allocatePages: count:uint64 -> [pointer to: uint8]?"},
    {"freePages:count:", "pa", 'v', "msg freePages: pages:[pointer to: uint8] count:uint64"},
    {"write:stream:", "si", 'v', "msg write: bytes:[slice of: uint8] stream:int32"},
    {"halt:", "i", 'v', "msg halt: reason:int32"},
    {"nanoseconds", "", 'n', "msg nanoseconds -> int64"},
};

}

void Analyzer::declarePlatformHooks(const ExtendsDecl* decl)
{
    if (!options_.freestanding) {
        error(decl->target, "sema.platformHosted",
              "'extends Platform' supplies the hooks of a freestanding program; build it with --profile=freestanding or --profile=uefi");
        return;
    }
    if (unit_->unitKind != UnitKind::program) {
        error(decl->target, "sema.invalidPlatform", "only a program supplies 'extends Platform' hooks, not a module");
        return;
    }
    for (const Node* protocol : decl->protocols) {
        error(protocol, "sema.invalidPlatform", "'Platform' takes no protocols");
    }
    ProgramInfo* saved = unitProgram_;
    unitProgram_ = &model_.platform;
    for (const Node* member : decl->members) {
        auto message = nodeCast<MessageDecl>(member);
        if (message == nullptr) {
            continue;
        }
        size_t before = model_.platform.messages.size();
        declareMessage(message);
        if (model_.platform.messages.size() > before) {
            checkPlatformHookSignature(model_.platform.messages.back());
        }
    }
    unitProgram_ = saved;
}

void Analyzer::checkPlatformHookSignature(const MessageInfo* message)
{
    const MessageDecl* decl = message->decl;
    const PlatformHook* hook = nullptr;
    std::string known;
    for (const PlatformHook& candidate : platformHooks) {
        known += (known.empty() ? "" : ", ") + std::string(candidate.selector);
        if (message->selector == candidate.selector) {
            hook = &candidate;
        }
    }
    if (hook == nullptr) {
        error(decl->selectorRange, "sema.unknownPlatformHook", "'Platform' has no hook '" + message->selector + "'; its hooks are " + known);
        return;
    }
    auto typeFor = [&](char code) -> const Type* {
        const Type* bytePointer = types_.pointerTo(types_.uint8(), false);
        switch (code) {
        case 'a':
            return types_.integer(64, false);
        case 'p':
            return bytePointer;
        case 'o':
            return types_.optionalOf(bytePointer);
        case 's':
            return types_.sliceOf(types_.uint8());
        case 'i':
            return types_.int32();
        case 'n':
            return types_.int64();
        default:
            return types_.voidType();
        }
    };
    std::string params = hook->params;
    bool valid = message->params.size() == params.size() && canonical(message->returnType) == typeFor(hook->result);
    for (size_t i = 0; valid && i < params.size(); ++i) {
        valid = canonical(message->params[i]->type) == typeFor(params[i]);
    }
    if (!valid) {
        error(decl->selectorRange, "sema.invalidPlatform",
              "the runtime calls '" + message->selector + "' as '" + hook->declaration + "'; declare it that way");
    }
}

void Analyzer::checkPlatformHooks()
{
    InterruptChecker checker(model_);
    for (const MessageInfo* message : model_.platform.messages) {
        auto violation = checker.message(message);
        if (!violation) {
            continue;
        }
        std::string chain = message->selector;
        for (const std::string& step : violation->path) {
            chain += " → " + step;
        }
        error(violation->site, "sema.platformUnsafe",
              "Platform hook '" + message->selector +
                  "' must not allocate or touch reference counting (the runtime calls it from inside its allocator and its traps): " +
                  chain + " " + violation->what);
    }
}

void Analyzer::checkFreestandingEntry(const Unit* unit)
{
    if (const MessageInfo* main = model_.program.main) {
        error(main->decl->selectorRange, "sema.invalidMain",
              "a freestanding program has no 'main'; it starts at the C export named by --entry (uefi: 'efi_main')");
    }
    const std::string& entry = options_.entrySymbol;
    if (entry.empty()) {
        return;
    }
    for (const MessageInfo* message : model_.program.messages) {
        if (message->externC && !message->externImport && message->cSymbol == entry) {
            return;
        }
    }
    error(unit->nameRange, "sema.noEntry",
          "freestanding program '" + unit->name + "' has no entry point '" + entry + "'; export it: 'extends " + unit->name +
              " { @[extern: \"C\"] msg " + entry + ": … { … } }'");
}

const Type* Analyzer::cpuidResultType()
{
    if (model_.cpuidRecord == nullptr) {
        auto record = std::make_unique<RecordInfo>();
        record->name = "CpuidResult";
        record->type = types_.addRecord(record.get());
        for (const char* name : {"eax", "ebx", "ecx", "edx"}) {
            FieldInfo field;
            field.name = name;
            field.type = types_.integer(32, false);
            field.index = static_cast<uint32_t>(record->fields.size());
            record->fields.push_back(field);
        }
        record->resolved = true;
        model_.cpuidRecord = std::move(record);
    }
    return model_.cpuidRecord->type;
}

const Type* Analyzer::checkCpuSend(const Node* send, const std::string& selector, const std::vector<const Node*>& arguments, SourceRange selectorRange)
{
    const CpuMessage* message = nullptr;
    for (const CpuMessage& candidate : cpuMessages) {
        if (selector == candidate.selector) {
            message = &candidate;
            break;
        }
    }
    if (message == nullptr) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        std::string known;
        for (const CpuMessage& candidate : cpuMessages) {
            known += (known.empty() ? "" : ", ") + std::string(candidate.selector);
        }
        error(selectorRange, "sema.unknownMessage", "'Cpu' doesn't understand '" + selector + "'; it understands " + known);
        return types_.error();
    }
    for (size_t i = 0; i < arguments.size(); ++i) {
        char code = message->arguments[i];
        checkArgument(arguments[i], types_.integer(code == 'w' ? 16 : code == 'd' ? 32 : 64, false));
    }
    if (message->privileged && !requireUnsafe(send, "'Cpu " + selector + "'", privilegedWhy)) {
        return types_.error();
    }
    const Type* result = message->result == 'q' ? types_.integer(64, false) : message->result == 'c' ? cpuidResultType() : types_.voidType();
    addSend(send, SendKind::cpuInstruction, selector, nullptr, result);
    return result;
}

const Type* Analyzer::checkPortUnary(const UnarySend* send, const Type* receiver, const Type* expected)
{
    const std::string& selector = send->selector;
    if (receiver->kind == TypeKind::meta && receiver->instance == types_.cpu()) {
        return checkCpuSend(send, selector, {}, send->selectorRange);
    }
    const Type* type = canonical(receiver);
    if (selector == "asPort" && (isInteger(decay(type)) || isPort(type))) {
        const Type* target = expected != nullptr ? canonical(expected) : nullptr;
        if (!isPort(target)) {
            error(send->selectorRange, "sema.portNeedsType",
                  "'asPort' takes its port type from context; declare it, as in 'com1: port of: uint8 := 0x3F8 asPort', or write 'asPort: T'");
            return types_.error();
        }
        if (!requireUnsafe(send, "'asPort'", hardwareWhy)) {
            return types_.error();
        }
        addSend(send, isPort(type) ? SendKind::portCast : SendKind::portFromInteger, selector, isPort(type) ? type : decay(type), target);
        return target;
    }
    if (!isPort(type)) {
        return nullptr;
    }
    if (selector == "asUInt16") {
        addSend(send, SendKind::portToInteger, selector, type, types_.integer(16, false));
        return types_.integer(16, false);
    }
    if (selector == "contents") {
        if (!requireUnsafe(send, "'contents'", hardwareWhy)) {
            return types_.error();
        }
        addSend(send, SendKind::portIn, selector, type, type->inner);
        return type->inner;
    }
    error(send->selectorRange, "sema.unknownMessage",
          "'" + typeName(type) + "' doesn't understand '" + selector + "'; a port understands contents, contents:, advancedBy:, asPort, asPort: and asUInt16");
    return types_.error();
}

const Type* Analyzer::checkPortKeyword(const KeywordSend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    if (receiver->kind == TypeKind::meta && receiver->instance == types_.cpu()) {
        return checkCpuSend(send, selector, std::vector<const Node*>(send->arguments.begin(), send->arguments.end()), selectorRange);
    }
    const Type* type = canonical(receiver);
    if (selector == "asPort:" && (isInteger(decay(type)) || isPort(type))) {
        const Type* meta = check(send->arguments[0], nullptr);
        if (meta == types_.error()) {
            return types_.error();
        }
        if (meta->kind != TypeKind::meta || meta->instance == nullptr || !isPortData(meta->instance)) {
            error(send->arguments[0], "sema.invalidPortType", "'asPort:' takes the width a port moves: uint8, uint16 or uint32");
            return types_.error();
        }
        if (!requireUnsafe(send, "'asPort:'", hardwareWhy)) {
            return types_.error();
        }
        const Type* result = types_.portOf(canonical(meta->instance));
        addSend(send, isPort(type) ? SendKind::portCast : SendKind::portFromInteger, selector, isPort(type) ? type : decay(type), result);
        return result;
    }
    if (!isPort(type)) {
        return nullptr;
    }
    if (selector == "contents:") {
        checkArgument(send->arguments[0], type->inner);
        if (!requireUnsafe(send, "'contents:'", hardwareWhy)) {
            return types_.error();
        }
        addSend(send, SendKind::portOut, selector, type, types_.voidType());
        return types_.voidType();
    }
    if (selector == "advancedBy:") {
        checkArgument(send->arguments[0], types_.int64());
        if (!requireUnsafe(send, "'advancedBy:'", hardwareWhy)) {
            return types_.error();
        }
        addSend(send, SendKind::portAdvance, selector, type, type);
        return type;
    }
    for (const Node* argument : send->arguments) {
        check(argument, nullptr);
    }
    error(selectorRange, "sema.unknownMessage",
          "'" + typeName(type) + "' doesn't understand '" + selector + "'; a port understands contents, contents:, advancedBy:, asPort, asPort: and asUInt16");
    return types_.error();
}

}
