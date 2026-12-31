#include "query.h"
#include "moduleSearch.h"

#include "ast/ast.h"
#include "source/pathText.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <sstream>

namespace bob::query {

namespace {

using namespace bob::ast;

std::string selectorOf(const Node* node, const sema::SendInfo& info)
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
    return info.op;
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

}

std::shared_ptr<Session> Session::analyzeFile(const std::string& path, sema::AnalyzeOptions options, std::string& error)
{
    std::ifstream in(pathFromUtf8(path), std::ios::binary);
    if (!in) {
        error = "cannot read '" + path + "'";
        return nullptr;
    }
    std::ostringstream text;
    text << in.rdbuf();
    std::string directory = path;
    size_t slash = directory.find_last_of("/\\");
    directory = slash == std::string::npos ? "." : directory.substr(0, slash);
    const std::vector<std::string> folders = sema::importFolders(directory);
    options.modulePaths.insert(options.modulePaths.begin(), folders.begin(), folders.end());
    options.assumedTarget = sema::systemOfFile(path, options.assumedTarget);
    return analyzeSource(text.str(), path, std::move(options));
}

std::shared_ptr<Session> Session::analyzeSource(std::string text, std::string path, sema::AnalyzeOptions options)
{
    std::shared_ptr<Session> session(new Session());
    session->file_ = std::make_unique<SourceFile>(std::move(path), std::move(text));
    session->analyze(std::move(options));
    return session;
}

void Session::analyze(sema::AnalyzeOptions options)
{
    parsed_ = parser::parseSource(file_->text(), diagnostics_);
    syntaxError_ = diagnostics_.errorCount() > 0;
    if (!syntaxError_) {
        options.source = file_.get();
        options.forTools = true;
        sema::analyze(parsed_.unit, model_, diagnostics_, options);
    }
}

const Node* Session::node(NodeId id) const
{
    return parsed_.arena != nullptr ? parsed_.arena->byId(id) : nullptr;
}

std::vector<const sema::ClassInfo*> Session::classes() const
{
    std::vector<const sema::ClassInfo*> result;
    for (const auto& info : model_.classes) {
        bool builtIn = info.get() == model_.fileClass || info.get() == model_.fieldMetaClass || info.get() == model_.messageMetaClass ||
                       info.get() == model_.threadOptionsClass || info.get() == model_.nativeThreadClass;
        if (homeOf(info->origin) == nullptr && info->decl != nullptr && !builtIn) {
            result.push_back(info.get());
        }
    }
    return result;
}

std::vector<const sema::RecordInfo*> Session::records() const
{
    std::vector<const sema::RecordInfo*> result;
    for (const auto& info : model_.records) {
        if (info->origin.module == nullptr && info->decl != nullptr) {
            result.push_back(info.get());
        }
    }
    return result;
}

std::vector<const sema::EnumInfo*> Session::enums() const
{
    std::vector<const sema::EnumInfo*> result;
    for (const auto& info : model_.enums) {
        bool builtIn = info.get() == model_.ioErrorEnum || info.get() == model_.fileModeEnum;
        if (info->origin.module == nullptr && info->decl != nullptr && !builtIn) {
            result.push_back(info.get());
        }
    }
    return result;
}

std::vector<const sema::BlockInfo*> Session::blocks() const
{
    std::vector<const sema::BlockInfo*> result;
    for (const auto& info : model_.blockInfos) {
        // Not the ones the analyzer makes (a `for … in` over `do:`): they have no source of their own.
        if (info->node != nullptr && info->node->id < model_.syntheticNodes.firstId()) {
            result.push_back(info.get());
        }
    }
    std::stable_sort(result.begin(), result.end(),
                     [](const sema::BlockInfo* a, const sema::BlockInfo* b) { return a->node->range.begin < b->node->range.begin; });
    return result;
}

std::vector<const sema::MessageInfo*> Session::programMessages() const
{
    return std::vector<const sema::MessageInfo*>(model_.program.messages.begin(), model_.program.messages.end());
}

SendSite Session::site(const Node* node, const sema::SendInfo& info) const
{
    return SendSite{node, &info, selectorOf(node, info), selectorOffset(node)};
}

std::vector<SendSite> Session::sends() const
{
    std::vector<SendSite> result;
    for (const auto& [id, info] : model_.sends) {
        if (const Node* found = node(id)) {
            result.push_back(site(found, info));
        }
    }
    std::sort(result.begin(), result.end(), [](const SendSite& a, const SendSite& b) { return a.offset < b.offset; });
    return result;
}

std::vector<SendSite> Session::sendsIn(const sema::MessageInfo* message) const
{
    std::vector<SendSite> result;
    if (message == nullptr || message->decl == nullptr || message->decl->body == nullptr || node(message->decl->id) == nullptr) {
        return result;
    }
    std::function<void(const Node*)> walk = [&](const Node* at) {
        if (at == nullptr) {
            return;
        }
        auto send = model_.sends.find(at->id);
        if (send != model_.sends.end()) {
            result.push_back(site(at, send->second));
        }
        for (const ChildRef& child : childrenOf(at)) {
            walk(child.node);
        }
    };
    walk(message->decl->body);
    std::sort(result.begin(), result.end(), [](const SendSite& a, const SendSite& b) { return a.offset < b.offset; });
    return result;
}

#define BOB_NAME(scope, kind) \
    case scope::kind:         \
        return #kind;

const char* sendKindName(sema::SendKind kind)
{
    using sema::SendKind;
    switch (kind) {
        BOB_NAME(SendKind, arithmetic)
        BOB_NAME(SendKind, bitwise)
        BOB_NAME(SendKind, shift)
        BOB_NAME(SendKind, comparison)
        BOB_NAME(SendKind, logicalAnd)
        BOB_NAME(SendKind, logicalOr)
        BOB_NAME(SendKind, negate)
        BOB_NAME(SendKind, absolute)
        BOB_NAME(SendKind, squareRoot)
        BOB_NAME(SendKind, boolNot)
        BOB_NAME(SendKind, conversion)
        BOB_NAME(SendKind, minimum)
        BOB_NAME(SendKind, maximum)
        BOB_NAME(SendKind, wrapArithmetic)
        BOB_NAME(SendKind, step)
        BOB_NAME(SendKind, saturateArithmetic)
        BOB_NAME(SendKind, coreCall)
        BOB_NAME(SendKind, staticCall)
        BOB_NAME(SendKind, recordConstructor)
        BOB_NAME(SendKind, interval)
        BOB_NAME(SendKind, blockInvoke)
        BOB_NAME(SendKind, inlineIf)
        BOB_NAME(SendKind, inlineToDo)
        BOB_NAME(SendKind, inlineTimesRepeat)
        BOB_NAME(SendKind, inlineIfNil)
        BOB_NAME(SendKind, newObject)
        BOB_NAME(SendKind, classStaticCall)
        BOB_NAME(SendKind, classVtableCall)
        BOB_NAME(SendKind, directMethodCall)
        BOB_NAME(SendKind, vtableCall)
        BOB_NAME(SendKind, dynamicSend)
        BOB_NAME(SendKind, superCall)
        BOB_NAME(SendKind, fieldGet)
        BOB_NAME(SendKind, fieldSet)
        BOB_NAME(SendKind, referenceCompare)
        BOB_NAME(SendKind, constructObject)
        BOB_NAME(SendKind, constant)
        BOB_NAME(SendKind, enumValue)
        BOB_NAME(SendKind, enumOrdinal)
        BOB_NAME(SendKind, enumSucc)
        BOB_NAME(SendKind, enumPred)
        BOB_NAME(SendKind, enumFromValue)
        BOB_NAME(SendKind, enumName)
        BOB_NAME(SendKind, enumConstruct)
        BOB_NAME(SendKind, enumMember)
        BOB_NAME(SendKind, enumIs)
        BOB_NAME(SendKind, enumQuery)
        BOB_NAME(SendKind, enumRange)
        BOB_NAME(SendKind, inlineEnumDo)
        BOB_NAME(SendKind, distinctValue)
        BOB_NAME(SendKind, distinctFromValue)
        BOB_NAME(SendKind, stringUtf16Count)
        BOB_NAME(SendKind, stringUtf16Into)
        BOB_NAME(SendKind, stringFromC)
        BOB_NAME(SendKind, opaqueValue)
        BOB_NAME(SendKind, opaqueFromValue)
        BOB_NAME(SendKind, subrangeFromValue)
        BOB_NAME(SendKind, optionalCompare)
        BOB_NAME(SendKind, bitSetLiteral)
        BOB_NAME(SendKind, bitSetOp)
        BOB_NAME(SendKind, bitSetIncludes)
        BOB_NAME(SendKind, bitSetCount)
        BOB_NAME(SendKind, bitSetValue)
        BOB_NAME(SendKind, bitSetFromValue)
        BOB_NAME(SendKind, bitSetMutate)
        BOB_NAME(SendKind, bitSetIsEmpty)
        BOB_NAME(SendKind, stringConcat)
        BOB_NAME(SendKind, stringCompare)
        BOB_NAME(SendKind, stringView)
        BOB_NAME(SendKind, stringViewCount)
        BOB_NAME(SendKind, stringByteAt)
        BOB_NAME(SendKind, stringIsEmpty)
        BOB_NAME(SendKind, stringPredicate)
        BOB_NAME(SendKind, hashValue)
        BOB_NAME(SendKind, stringSplit)
        BOB_NAME(SendKind, stringJoin)
        BOB_NAME(SendKind, printString)
        BOB_NAME(SendKind, charValue)
        BOB_NAME(SendKind, charFromValue)
        BOB_NAME(SendKind, stringFromChar)
        BOB_NAME(SendKind, arrayLiteral)
        BOB_NAME(SendKind, setLiteral)
        BOB_NAME(SendKind, fixedArrayLiteral)
        BOB_NAME(SendKind, tupleLiteral)
        BOB_NAME(SendKind, containerCount)
        BOB_NAME(SendKind, containerIsEmpty)
        BOB_NAME(SendKind, containerAt)
        BOB_NAME(SendKind, containerAtPut)
        BOB_NAME(SendKind, containerAtIfAbsent)
        BOB_NAME(SendKind, containerIncludes)
        BOB_NAME(SendKind, containerAdd)
        BOB_NAME(SendKind, containerRemove)
        BOB_NAME(SendKind, arrayFirst)
        BOB_NAME(SendKind, arrayLast)
        BOB_NAME(SendKind, arrayRemoveLast)
        BOB_NAME(SendKind, arraySwap)
        BOB_NAME(SendKind, arrayDetach)
        BOB_NAME(SendKind, arrayReattach)
        BOB_NAME(SendKind, arrayElements)
        BOB_NAME(SendKind, dictionaryKeys)
        BOB_NAME(SendKind, dictionaryValues)
        BOB_NAME(SendKind, inlineDo)
        BOB_NAME(SendKind, collectionRange)
        BOB_NAME(SendKind, constantValue)
        BOB_NAME(SendKind, metaInfo)
        BOB_NAME(SendKind, metaFields)
        BOB_NAME(SendKind, compilerDiagnostic)
        BOB_NAME(SendKind, classOf)
        BOB_NAME(SendKind, namedClass)
        BOB_NAME(SendKind, className)
        BOB_NAME(SendKind, classSuperclass)
        BOB_NAME(SendKind, classIsKindOf)
        BOB_NAME(SendKind, classRespondsTo)
        BOB_NAME(SendKind, classCompare)
        BOB_NAME(SendKind, objectIsOnStack)
        BOB_NAME(SendKind, objectSupports)
        BOB_NAME(SendKind, classFields)
        BOB_NAME(SendKind, classMessages)
        BOB_NAME(SendKind, classProtocols)
        BOB_NAME(SendKind, classGetField)
        BOB_NAME(SendKind, classQualifiedName)
        BOB_NAME(SendKind, classSetField)
        BOB_NAME(SendKind, classPerform)
        BOB_NAME(SendKind, classNew)
        BOB_NAME(SendKind, classNamed)
        BOB_NAME(SendKind, pointerAddress)
        BOB_NAME(SendKind, pointerLoad)
        BOB_NAME(SendKind, pointerStore)
        BOB_NAME(SendKind, pointerAdvance)
        BOB_NAME(SendKind, pointerFromInteger)
        BOB_NAME(SendKind, pointerCast)
        BOB_NAME(SendKind, pointerToInteger)
        BOB_NAME(SendKind, pointerSlice)
        BOB_NAME(SendKind, sliceCount)
        BOB_NAME(SendKind, sliceIsEmpty)
        BOB_NAME(SendKind, sliceAt)
        BOB_NAME(SendKind, sliceAtPut)
        BOB_NAME(SendKind, cFunctionInvoke)
        BOB_NAME(SendKind, blockContext)
        BOB_NAME(SendKind, portFromInteger)
        BOB_NAME(SendKind, portCast)
        BOB_NAME(SendKind, portIn)
        BOB_NAME(SendKind, portOut)
        BOB_NAME(SendKind, portAdvance)
        BOB_NAME(SendKind, portToInteger)
        BOB_NAME(SendKind, cpuInstruction)
        BOB_NAME(SendKind, interruptEntry)
        BOB_NAME(SendKind, ioOperation)
        BOB_NAME(SendKind, taskOperation)
        BOB_NAME(SendKind, executorOperation)
        BOB_NAME(SendKind, lockOperation)
        BOB_NAME(SendKind, deferredSend)
        BOB_NAME(SendKind, extensionCall)
        BOB_NAME(SendKind, failureHandler)
        BOB_NAME(SendKind, contractCheck)
        BOB_NAME(SendKind, vectorOperation)
        BOB_NAME(SendKind, optionalOr)
    }
    return "unknown";
}

const char* typeKindName(sema::TypeKind kind)
{
    using sema::TypeKind;
    switch (kind) {
        BOB_NAME(TypeKind, error)
        BOB_NAME(TypeKind, voidType)
        BOB_NAME(TypeKind, boolType)
        BOB_NAME(TypeKind, integer)
        BOB_NAME(TypeKind, real)
        BOB_NAME(TypeKind, record)
        BOB_NAME(TypeKind, meta)
        BOB_NAME(TypeKind, placeholder)
        BOB_NAME(TypeKind, block)
        BOB_NAME(TypeKind, blockToInfer)
        BOB_NAME(TypeKind, classType)
        BOB_NAME(TypeKind, optional)
        BOB_NAME(TypeKind, nilType)
        BOB_NAME(TypeKind, enumType)
        BOB_NAME(TypeKind, subrange)
        BOB_NAME(TypeKind, string)
        BOB_NAME(TypeKind, character)
        BOB_NAME(TypeKind, array)
        BOB_NAME(TypeKind, dictionary)
        BOB_NAME(TypeKind, hashtable)
        BOB_NAME(TypeKind, set)
        BOB_NAME(TypeKind, fixedArray)
        BOB_NAME(TypeKind, metaInfo)
        BOB_NAME(TypeKind, compilerObject)
        BOB_NAME(TypeKind, stringView)
        BOB_NAME(TypeKind, classObject)
        BOB_NAME(TypeKind, reflector)
        BOB_NAME(TypeKind, pointer)
        BOB_NAME(TypeKind, slice)
        BOB_NAME(TypeKind, cFunction)
        BOB_NAME(TypeKind, ioPort)
        BOB_NAME(TypeKind, cpu)
        BOB_NAME(TypeKind, target)
        BOB_NAME(TypeKind, console)
        BOB_NAME(TypeKind, clock)
        BOB_NAME(TypeKind, thread)
        BOB_NAME(TypeKind, task)
        BOB_NAME(TypeKind, taskGroup)
        BOB_NAME(TypeKind, taskPool)
        BOB_NAME(TypeKind, semaphore)
        BOB_NAME(TypeKind, interrupts)
        BOB_NAME(TypeKind, opaque)
        BOB_NAME(TypeKind, vector)
        BOB_NAME(TypeKind, payloadEnum)
    }
    return "unknown";
}

#undef BOB_NAME

}
