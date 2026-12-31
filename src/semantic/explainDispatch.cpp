#include "explainDispatch.h"

#include <algorithm>
#include <vector>

namespace bob::sema {

namespace {

using namespace bob::ast;

const char* overflowName(OverflowMode mode)
{
    switch (mode) {
    case OverflowMode::trap:
        return "trap";
    case OverflowMode::wrap:
        return "wrap";
    case OverflowMode::saturate:
        return "saturate";
    }
    return "trap";
}

uint32_t selectorOffset(const Node* node)
{
    if (auto unary = nodeCast<UnarySend>(node)) {
        return unary->selectorRange.begin;
    }
    if (auto binary = nodeCast<BinarySend>(node)) {
        return binary->selectorRange.begin;
    }
    if (auto keyword = nodeCast<KeywordSend>(node)) {
        return keyword->partRanges.empty() ? node->range.begin : keyword->partRanges.front().begin;
    }
    return node->range.begin;
}

std::string selectorOf(const Node* node)
{
    if (auto unary = nodeCast<UnarySend>(node)) {
        return unary->selector;
    }
    if (auto binary = nodeCast<BinarySend>(node)) {
        return binary->selector;
    }
    if (auto keyword = nodeCast<KeywordSend>(node)) {
        return keyword->selector;
    }
    return "?";
}

std::string whyTable(const SendInfo& send)
{
    return mayRunUnseen(send) ? "@[open], so another module may override it" : "overridden below it";
}

std::string describe(const SendInfo& send, const SemanticModel& model)
{
    std::string type = send.operandType != nullptr ? send.operandType->name : "";
    const bool isMessage = send.target != nullptr && send.target->owner != nullptr && send.target->self != nullptr && send.classInfo != nullptr;
    const ClassInfo* found = isMessage ? send.classInfo->classWith(send.target) : nullptr;
    const bool inDll = found != nullptr && found->origin.module != nullptr && !found->origin.module->dll.empty();
    const std::string throughDll = inDll ? "tier 1v, call to '" + found->name + ">>" + send.target->selector + "' through " + found->origin.module->dll +
                                               ", which looks it up in the receiver's class (a later version may override it)"
                                         : "";
    switch (send.kind) {
    case SendKind::arithmetic:
    case SendKind::shift:
    case SendKind::negate:
    case SendKind::absolute:
    case SendKind::squareRoot:
        return "tier 0, intrinsic " + type + " (overflow: " + overflowName(send.overflow) + ")";
    case SendKind::step:
        return "tier 0, intrinsic " + type + " (overflow: " + overflowName(send.overflow) + "), which changes its receiver in place";
    case SendKind::wrapArithmetic:
        return "tier 0, intrinsic " + type + " (always wraps)";
    case SendKind::saturateArithmetic:
        return "tier 0, intrinsic " + type + " (always saturates)";
    case SendKind::bitwise:
    case SendKind::comparison:
    case SendKind::minimum:
    case SendKind::maximum:
    case SendKind::boolNot:
    case SendKind::vectorOperation:
        return "tier 0, intrinsic " + type;
    case SendKind::logicalAnd:
    case SendKind::logicalOr:
        return "tier 0, intrinsic short-circuit branch";
    case SendKind::conversion:
        return "tier 0, intrinsic checked conversion " + type + " -> " + send.resultType->name;
    case SendKind::coreCall:
        return "tier 1, call to '" + send.core->extension->type->name + " " + send.core->selector + "' in bob's core, inlined when optimizing";
    case SendKind::staticCall:
        return "tier 1, direct call to '" + model.program.name + " " + send.target->selector + "'";
    case SendKind::recordConstructor:
        return "tier 1, record construction (no call)";
    case SendKind::enumConstruct:
        return "tier 0, payload enum construction (no call)";
    case SendKind::enumMember:
        return "tier 0, payload enum member name (no code)";
    case SendKind::enumIs:
    case SendKind::enumQuery:
        return "tier 0, intrinsic payload enum tag test (no call)";
    case SendKind::blockInvoke:
        return "block call, indirect through the block's function pointer";
    case SendKind::blockContext:
        return "tier 0, sets the block's context entries (no call)";
    case SendKind::inlineIf:
    case SendKind::inlineToDo:
    case SendKind::inlineTimesRepeat:
        return "tier 0, inlined control flow (no closure created)";
    case SendKind::inlineIfNil:
        return "tier 0, inlined nil test (no closure created)";
    case SendKind::optionalOr:
        return "tier 0, inlined nil test choosing the value or the default";
    case SendKind::referenceCompare:
        return "tier 0, intrinsic reference identity";
    case SendKind::newObject:
        return "allocation of a '" + send.classInfo->name + "' (runs its field initializers)";
    case SendKind::constructObject:
        return "construction of a '" + send.classInfo->name + "' (" + std::to_string(send.fields.size()) +
               " field(s) passed, then the other fields' initializers and each class's init)";
    case SendKind::classStaticCall:
        if (inDll) {
            return throughDll;
        }
        return "tier 1, direct call to class-side '" +
               (send.target->owner != nullptr ? send.target->owner->name : typeName(send.target->extension->type)) + " " + send.target->selector + "'";
    case SendKind::classVtableCall:
        if (inDll) {
            return throughDll;
        }
        return "tier 1v, class table slot " + std::to_string(send.slot) + " of '" + send.classInfo->name + "' (class-side, " + whyTable(send) + ")";
    case SendKind::directMethodCall:
        if (inDll) {
            return throughDll;
        }
        return "tier 1, direct call to '" + send.target->owner->name + ">>" + send.target->selector +
               "' (the only implementation in the hierarchy below '" + send.classInfo->name + "')";
    case SendKind::extensionCall:
        return "tier 1, direct call to the extension message '" + typeName(send.target->self->type) + ">>" + send.target->selector + "'" +
               (send.target->isMutating ? ", which changes its receiver in place" : "");
    case SendKind::superCall:
        if (isMessage && send.classInfo->mayChangeInDll(send.target)) {
            return "tier 1v, vtable slot " + std::to_string(send.classInfo->slotOf(send.target->selector)) + " of '" + send.classInfo->name +
                   "' (super; a later version of a DLL may override it)";
        }
        return "tier 1, direct call to '" + send.target->owner->name + ">>" + send.target->selector + "' (super)";
    case SendKind::vtableCall:
        if (inDll) {
            return throughDll;
        }
        return "tier 1v, vtable slot " + std::to_string(send.slot) + " of '" + send.classInfo->name + "' (" + whyTable(send) + ")";
    case SendKind::dynamicSend:
        return "tier 2, itable '" + send.classInfo->name + "' slot " + std::to_string(send.slot) + " (receiver is a protocol)";
    case SendKind::fieldGet:
        return "tier 0, inlined field read";
    case SendKind::fieldSet:
        return "tier 0, inlined field write";
    case SendKind::interval:
    case SendKind::enumRange:
    case SendKind::collectionRange:
        return "";
    case SendKind::constant:
        return "tier 0, compile-time constant";
    case SendKind::constantValue:
        return "tier 0, compile-time constant (embedded, no code runs)";
    case SendKind::metaInfo:
        return "";
    case SendKind::metaFields:
        return "tier 0, an array of FieldMeta built from compile-time constants";
    case SendKind::compilerDiagnostic:
        return "compile time only";
    case SendKind::inlineEnumDo:
    case SendKind::inlineDo:
        return "tier 0, inlined loop over " + type + " (no closure created)";
    case SendKind::printString:
        return "tier 1, runtime call (" + type + " printString)";
    case SendKind::hashValue:
        if (isPayloadEnum(send.operandType) || isTuple(send.operandType)) {
            return "tier 1, call to the hash bobc makes for " + type;
        }
        return isString(send.operandType) ? "tier 1, runtime call (string hash)" : "tier 0, intrinsic " + type + " hash";
    case SendKind::stringConcat:
    case SendKind::stringCompare:
    case SendKind::stringPredicate:
    case SendKind::stringSplit:
    case SendKind::stringJoin:
    case SendKind::stringFromUtf8:
    case SendKind::stringFromUtf8Lossy:
    case SendKind::stringToUtf8:
    case SendKind::stringUtf16Count:
    case SendKind::stringUtf16Into:
    case SendKind::stringFromC:
    case SendKind::stringFromChar:
    case SendKind::stringViewCount:
    case SendKind::enumName:
    case SendKind::arrayLiteral:
    case SendKind::setLiteral:
    case SendKind::containerAdd:
    case SendKind::containerRemove:
    case SendKind::containerIncludes:
    case SendKind::containerAtIfAbsent:
    case SendKind::arrayRemoveLast:
    case SendKind::dictionaryKeys:
    case SendKind::dictionaryValues:
        return "tier 1, runtime call";
    case SendKind::classOf:
        return "tier 0, intrinsic load of the object's class";
    case SendKind::namedClass:
        return "tier 0, the class descriptor of '" + send.classInfo->name + "' (a constant)";
    case SendKind::className:
    case SendKind::classSuperclass:
        return "tier 0, intrinsic read of the class descriptor";
    case SendKind::objectIsOnStack:
        return "tier 0, intrinsic test of the object header's stack flag";
    case SendKind::objectSupports:
        return std::string("tier 1, runtime test of the object's class against the ") + (send.classInfo->isProtocol ? "protocol" : "class") + " '" +
               send.classInfo->name + "'";
    case SendKind::classIsKindOf:
    case SendKind::classRespondsTo:
    case SendKind::classFields:
    case SendKind::classMessages:
    case SendKind::classProtocols:
        return "tier 1, runtime call (reflection)";
    case SendKind::classGetField:
        return "tier 1, runtime field lookup (checked against the stored type), then a load";
    case SendKind::classSetField:
        return "tier 1, runtime field lookup (checked against the stored type, needs invoke), then a store";
    case SendKind::classPerform:
        return "tier 3, runtime message lookup by selector text (checked against the stored signature), then a call through its thunk";
    case SendKind::classNew:
        return "tier 1, runtime call (the class's default constructor, checked against the expected type)";
    case SendKind::classNamed:
        return "tier 1, runtime search of the class registry";
    case SendKind::classQualifiedName:
        return "tier 0, intrinsic read of the class's introspection table";
    case SendKind::containerAt:
    case SendKind::containerAtPut:
    case SendKind::arraySwap:
        return send.operandType != nullptr && (send.operandType->kind == TypeKind::array || send.operandType->kind == TypeKind::fixedArray || send.operandType->kind == TypeKind::slice)
                   ? "tier 0, intrinsic " + std::string(send.operandType->kind == TypeKind::fixedArray ? "unchecked index (the index type is the range)" : "bounds-checked index")
                   : "tier 1, runtime hash lookup";
    case SendKind::portIn:
    case SendKind::portOut:
        return std::string("tier 0, one '") + (send.kind == SendKind::portIn ? "in" : "out") + "' instruction (" + type + ")";
    case SendKind::cpuInstruction:
        return "tier 0, the processor instruction for 'Cpu " + send.op + "'";
    case SendKind::failureHandler:
        return "inlined: the receiver's failure flag is tested and the 'ifFailed { }' block runs in place";
    default:
        return "tier 0, intrinsic";
    }
}

}

std::string describeDispatch(const SendInfo& send, const SemanticModel& model)
{
    std::string text = describe(send, model);
    return !text.empty() && send.answers != nullptr ? text + ", answers its receiver" : text;
}

std::string explainDispatch(const SemanticModel& model, const ast::AstArena& arena, const SourceFile& file)
{
    struct Line {
        uint32_t offset;
        std::string text;
    };
    std::vector<Line> lines;
    auto position = [&](uint32_t offset) {
        LineColumn at = file.lineColumn(offset);
        return file.path() + ":" + std::to_string(at.line) + ":" + std::to_string(at.column) + ": ";
    };

    for (const auto& [id, send] : model.sends) {
        const Node* node = arena.byId(id);
        std::string description = describeDispatch(send, model);
        if (node == nullptr || description.empty()) {
            continue;
        }
        uint32_t offset = selectorOffset(node);
        lines.push_back({offset, position(offset) + "'" + selectorOf(node) + "' -> " + description});
    }
    for (const auto& [id, setter] : model.writeBacks) {
        const Node* node = arena.byId(id);
        if (node != nullptr && setter != nullptr) {
            uint32_t offset = selectorOffset(node);
            lines.push_back({offset, position(offset) + "'" + setter->selector + "' (stores the changed value) -> " +
                                         describeDispatch(*model.sendOf(setter), model)});
        }
    }
    // Where each object a message creates lives.
    for (const auto& [id, classInfo] : model.defaultObjects) {
        const Node* node = arena.byId(id);
        if (node != nullptr && model.stackObjects.count(id) == 0) {
            lines.push_back({node->range.begin, position(node->range.begin) + "'" + classInfo->name + "' object -> heap (it may outlive this frame)"});
        }
    }
    for (const auto& [id, object] : model.stackObjects) {
        const Node* node = arena.byId(id);
        if (node != nullptr) {
            lines.push_back({node->range.begin, position(node->range.begin) + "'" + object.classInfo->name + "' object '" + object.local->name +
                                                    "' -> stack (it doesn't outlive this frame; no reference counting)"});
        }
    }
    for (const auto& [id, block] : model.blocks) {
        const Node* node = arena.byId(id);
        if (node == nullptr || block->inlined) {
            continue;
        }
        std::string text = position(node->range.begin) + "block -> compiled to function '" + block->symbolName + "'";
        if (block->captures.empty()) {
            text += ", captures nothing";
        }
        else if (model.stackBlocks.count(block) != 0) {
            text += ", captures ";
            for (size_t i = 0; i < block->captures.size(); ++i) {
                text += (i == 0 ? "" : ", ") + capturedName(block->captures[i]);
            }
            text += " by reference (stack environment, no allocation)";
        }
        else {
            text += ", captures ";
            for (size_t i = 0; i < block->captures.size(); ++i) {
                const LocalInfo* captured = block->captures[i];
                bool copied = captureHolding(model, block, captured) == CaptureHolding::copy;
                text += (i == 0 ? "" : ", ") + capturedName(captured) + (copied ? " (copied)" : " (boxed)");
            }
            auto why = model.blockEscapes.find(block);
            text += " -> heap closure" + (why != model.blockEscapes.end() ? " (" + why->second + ")" : std::string());
        }
        text += std::string(" [") + blockRepresentationName(blockRepresentation(model, block)) + "]";
        lines.push_back({node->range.begin, text});
    }

    // An unused side has no code, so nothing in it is explained but why.
    std::vector<Line> unused;
    std::vector<SourceRange> ranges;
    for (const auto& [id, side] : model.unusedSides) {
        if (arena.byId(id) == side.side) {
            ranges.push_back(side.side->range);
            unused.push_back({side.side->range.begin, position(side.side->range.begin) + "not compiled: " + side.why});
        }
    }
    const auto isUnused = [&](uint32_t offset, bool isSide) {
        return std::any_of(ranges.begin(), ranges.end(),
                           [&](const SourceRange& range) { return (isSide ? range.begin < offset : range.begin <= offset) && offset < range.end; });
    };
    std::erase_if(lines, [&](const Line& line) { return isUnused(line.offset, false); });
    std::erase_if(unused, [&](const Line& line) { return isUnused(line.offset, true); });
    lines.insert(lines.end(), unused.begin(), unused.end());

    std::stable_sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.offset < b.offset; });
    std::string out;
    for (const Line& line : lines) {
        out += line.text + "\n";
    }
    return out;
}

std::string explainEffects(const SemanticModel& model, const SourceFile& file)
{
    struct Line {
        uint32_t offset;
        std::string text;
    };
    std::vector<Line> lines;
    for (const auto& message : model.messages) {
        const MessageDecl* decl = message->decl;
        const bool isElsewhere = homeOf(message->owner != nullptr ? message->owner->origin : message->origin) != nullptr;   // another module's source
        if (decl == nullptr || isElsewhere || message->imported || message->compileTimeOnly || message->isRequired) {
            continue;
        }
        LineColumn at = file.lineColumn(decl->selectorRange.begin);
        std::string name = message->owner != nullptr ? message->owner->name + " " + message->selector
                           : message->extension != nullptr ? message->extension->type->name + " " + message->selector
                                                           : message->selector;
        std::string text = file.path() + ":" + std::to_string(at.line) + ":" + std::to_string(at.column) + ": '" + name + "' -> ";
        std::string runs;
        for (size_t i = 0; i < message->runsBlockParam.size() && i < message->params.size(); ++i) {
            if (message->runsBlockParam[i]) {
                runs += (runs.empty() ? "'" : ", '") + message->params[i]->name + "'";
            }
        }
        if (message->mayAllocate) {
            text += "may allocate: " + allocationReasonOf(*message);
        }
        else {
            text += std::string("noalloc (") + (message->noalloc ? "declared" : "inferred") + ")";
            if (!runs.empty()) {
                text += ", if the blocks it runs are: " + runs;
            }
            else if (model.borrowedMessages.count(message.get()) != 0) {
                text += ", borrows its references (no retain or release)";
            }
        }
        if (message->executor != nullptr) {
            text += "; runs on '" + message->executor->name + "'";
        }
        lines.push_back({decl->selectorRange.begin, text});
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.offset < b.offset; });
    std::string out;
    for (const Line& line : lines) {
        out += line.text + "\n";
    }
    return out;
}

}
