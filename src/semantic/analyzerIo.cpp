// Console, Clock and File (design §10.3). They're built-in names like `Cpu`, so a
// unit's own declaration of the same name wins. Failures are values: a plain send
// answers an optional (or bool), and `…ifFailed: { [e] … }` runs the block with
// the IoError instead, its value standing in for the result.

#include "abi.h"
#include "analyzerInternal.h"

namespace bob::sema::detail {

namespace {

const char* const consoleMessages = "print:, printLine:, error: and readLine";
const char* const clockMessages = "nanoseconds, wallNanoseconds and nanosecondsToRun:";
const char* const fileClassMessages = "readText:, readBytes:, write:to: and open:mode: (each also with ifFailed:)";
const char* const fileMessages = "readInto:, write:, seek: (each also with ifFailed:), size, isOpen and close";

bool endsWithIfFailed(const std::string& selector)
{
    return selector.size() > 9 && selector.compare(selector.size() - 9, 9, "ifFailed:") == 0;
}

}

EnumInfo* Analyzer::builtinEnum(const char* name, const char* const* members, size_t count)
{
    auto info = std::make_unique<EnumInfo>();
    info->name = name;
    info->storage = types_.int32();
    info->type = types_.addEnum(info.get(), info->storage);
    for (size_t i = 0; i < count; ++i) {
        EnumMemberInfo member;
        member.name = members[i];
        member.value = i;
        member.ordinal = static_cast<uint32_t>(i);
        info->members.push_back(member);
    }
    EnumInfo* raw = info.get();
    model_.enums.push_back(std::move(info));
    return raw;
}

void Analyzer::ensureIoType(const std::string& name, const Node* where)
{
    bool isFile = name == "File";
    bool isError = name == "IoError";
    bool isMode = name == "FileMode";
    if (!isFile && !isError && !isMode) {
        return;
    }
    if ((isFile && model_.fileClass != nullptr) || (isError && model_.ioErrorEnum != nullptr) || (isMode && model_.fileModeEnum != nullptr)) {
        return;
    }
    if (model_.recordNamed(name) != nullptr || model_.classNamed(name) != nullptr || model_.enumNamed(name) != nullptr ||
        model_.namedType(name) != nullptr) {
        return;
    }
    if (isError) {
        model_.ioErrorEnum = builtinEnum("IoError", abi::ioErrorNames, std::size(abi::ioErrorNames));
        return;
    }
    if (isMode) {
        model_.fileModeEnum = builtinEnum("FileMode", abi::fileModeNames, std::size(abi::fileModeNames));
        return;
    }
    if (options_.freestanding && where != nullptr) {
        error(where, "sema.platformHosted", "'File' needs an operating system; a freestanding program has none");
    }
    ClassInfo* file = synthesizeMetaClass("File", {{"handle", types_.int64()}});
    file->fields[0].isPublic = false;
    file->reflectLevel = ReflectLevel::none;
    model_.fileClass = file;
    ensureIoType("IoError", nullptr);
    ensureIoType("FileMode", nullptr);
}

// A string, an `array of: uint8`, a fixed array of uint8 or a `slice of: uint8`
// to write from; with `writable`, a fixed array variable or a slice to read into.
bool Analyzer::checkIoBytes(const Node* argument, const char* selector, bool writable)
{
    // An array literal written here is bytes: `File write: [104, 105] to: path`.
    const Type* type = canonical(check(argument, writable ? nullptr : types_.arrayOf(types_.uint8())));
    if (type == types_.error()) {
        return false;
    }
    bool bytes = type->inner != nullptr && canonical(type->inner) == types_.uint8();
    bool slice = type->kind == TypeKind::slice && bytes;
    bool fixed = type->kind == TypeKind::fixedArray && bytes;
    if (writable) {
        if (!slice && !fixed) {
            error(argument, "sema.typeMismatch",
                  std::string("'") + selector + "' reads into a fixed array of uint8 (a variable, such as 'buffer: array of: uint8 by: [0 to: 4095]') "
                  "or a 'slice of: uint8', not a '" + typeName(type) + "'");
            return false;
        }
        if (fixed) {
            requireMutable(argument, selector);
        }
        return true;
    }
    bool array = type->kind == TypeKind::array && bytes;
    if (!slice && !fixed && !array && !isString(type)) {
        error(argument, "sema.typeMismatch",
              std::string("'") + selector + "' writes a string, an 'array of: uint8', a fixed array of uint8 or a 'slice of: uint8', not a '" +
                  typeName(type) + "'");
        return false;
    }
    return true;
}

// `{ [e] … }`: e is the IoError. For a send with a result the block's value stands
// in for it, unless the block leaves (return, break).
void Analyzer::checkFailureBlock(const Node* argument, const std::string& selector, const Type* result)
{
    auto literal = nodeCast<BlockLiteral>(argument);
    if (literal == nullptr || literal->params.size() != 1) {
        check(argument, nullptr);
        error(argument, "sema.inlinedNeedsBlock", "'" + selector + "' needs a block literal with one parameter, the IoError, such as '{ [e] ... }'");
        return;
    }
    ensureIoType("IoError", nullptr);
    const Type* errorType = model_.ioErrorEnum->type;
    auto param = static_cast<const BlockParam*>(literal->params[0]);
    if (param->type != nullptr) {
        const Type* declared = resolveType(param->type);
        if (declared != types_.error() && canonical(declared) != errorType) {
            error(param, "sema.typeMismatch", "the block's parameter is the 'IoError'");
        }
    }
    BlockInfo* info = newBlockInfo(literal, true);
    pushScope();
    LocalInfo* local = declareLocal(param->name, errorType, param, param->range);
    local->readOnly = true;
    info->params.push_back(local);
    model_.localRefs[param->id] = local;
    if (result == types_.voidType()) {
        checkStatements(literal->statements);
        popScope();
        remember(literal, types_.voidType());
        return;
    }
    const Type* value = checkBlockValue(literal->statements, result, false);
    popScope();
    remember(literal, value);
    if (!alwaysReturns(literal->statements)) {
        requireAssignable(argument, value, result, "produce");
    }
}

const Type* Analyzer::checkIoUnary(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    if (receiver->kind == TypeKind::meta && receiver->instance == types_.console()) {
        if (selector == "readLine") {
            const Type* result = types_.optionalOf(types_.string());
            addSend(send, SendKind::ioOperation, selector, receiver, result);
            return result;
        }
        error(send->selectorRange, "sema.unknownMessage", "'Console' doesn't understand '" + selector + "'; it understands " + consoleMessages);
        return types_.error();
    }
    if (receiver->kind == TypeKind::meta && receiver->instance == types_.clock()) {
        if (selector == "nanoseconds" || selector == "wallNanoseconds") {
            addSend(send, SendKind::ioOperation, selector, receiver, types_.int64());
            return types_.int64();
        }
        error(send->selectorRange, "sema.unknownMessage", "'Clock' doesn't understand '" + selector + "'; it understands " + clockMessages);
        return types_.error();
    }
    if (model_.fileClass == nullptr || canonical(receiver) != model_.fileClass->type) {
        return nullptr;
    }
    const Type* result = nullptr;
    if (selector == "size") {
        result = types_.optionalOf(types_.int64());
    }
    else if (selector == "isOpen") {
        result = types_.boolType();
    }
    else if (selector == "close") {
        result = types_.voidType();
    }
    else {
        error(send->selectorRange, "sema.unknownMessage", "'File' doesn't understand '" + selector + "'; it understands " + fileMessages);
        return types_.error();
    }
    addSend(send, SendKind::ioOperation, selector, model_.fileClass->type, result);
    return result;
}

const Type* Analyzer::checkIoKeyword(const KeywordSend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    const std::vector<Node*>& args = send->arguments;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    bool isConsole = receiver->kind == TypeKind::meta && receiver->instance == types_.console();
    bool isClock = receiver->kind == TypeKind::meta && receiver->instance == types_.clock();
    bool isFileClass = receiver->kind == TypeKind::meta && model_.fileClass != nullptr && receiver->instance == model_.fileClass->type;
    bool isFile = model_.fileClass != nullptr && canonical(receiver) == model_.fileClass->type;
    if (!isConsole && !isClock && !isFileClass && !isFile) {
        return nullptr;
    }
    auto unknown = [&](const char* who, const char* known) {
        for (const Node* argument : args) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage", std::string("'") + who + "' doesn't understand '" + selector + "'; it understands " + known);
        return types_.error();
    };
    auto done = [&](const Type* result) {
        addSend(send, SendKind::ioOperation, selector, isFile ? model_.fileClass->type : receiver, result);
        return result;
    };

    if (isConsole) {
        if (selector != "print:" && selector != "printLine:" && selector != "error:") {
            return unknown("Console", consoleMessages);
        }
        checkArgument(args[0], types_.string());
        return done(types_.voidType());
    }
    if (isClock) {
        if (selector != "nanosecondsToRun:") {
            return unknown("Clock", clockMessages);
        }
        const Type* value = checkInlinedBranch(args[0], "nanosecondsToRun:", nullptr);
        if (value == types_.error()) {
            return types_.error();
        }
        return done(types_.int64());
    }

    bool failing = endsWithIfFailed(selector);
    std::string base = failing ? selector.substr(0, selector.size() - 9) : selector;
    const Type* bytesArray = types_.arrayOf(types_.uint8());
    const Type* result = nullptr;
    if (isFileClass) {
        if (base == "readText:" || base == "readBytes:") {
            checkArgument(args[0], types_.string());
            result = base == "readText:" ? types_.string() : bytesArray;
        }
        else if (base == "write:to:") {
            checkIoBytes(args[0], "write:to:", false);
            checkArgument(args[1], types_.string());
            result = types_.voidType();
        }
        else if (base == "open:mode:") {
            checkArgument(args[0], types_.string());
            ensureIoType("FileMode", nullptr);
            checkArgument(args[1], model_.fileModeEnum->type);
            result = model_.fileClass->type;
        }
        else {
            return unknown("File", fileClassMessages);
        }
    }
    else {
        if (base == "readInto:") {
            checkIoBytes(args[0], "readInto:", true);
            result = types_.int64();
        }
        else if (base == "write:") {
            checkIoBytes(args[0], "write:", false);
            result = types_.voidType();
        }
        else if (base == "seek:") {
            checkArgument(args[0], types_.int64());
            result = types_.voidType();
        }
        else {
            return unknown("File", fileMessages);
        }
    }
    if (failing) {
        checkFailureBlock(args.back(), selector, result);
        return done(result);
    }
    // Without a failure block: an optional result, or true when a send with none succeeds.
    return done(result == types_.voidType() ? types_.boolType() : types_.optionalOf(result));
}

}
