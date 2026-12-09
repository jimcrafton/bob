// Console, Clock and File (design §10.3). They're built-in names like `Cpu`, so a
// unit's own declaration of the same name wins. File's failing sends fail with an
// IoError through the general error handling (design §5.6 item 4).

#include "abi.h"
#include "analyzerInternal.h"

namespace bob::sema::detail {

namespace {

const char* const consoleMessages = "print:, printLine:, error:, readLine, writeTrace and trace";
const char* const clockMessages = "nanoseconds, wallNanoseconds and nanosecondsToRun:";
const char* const fileClassMessages = "readText:, readBytes:, write:to: and open:mode:";
const char* const fileMessages = "readInto:, write:, seek:, size, isOpen and close";
const char* const libraryClassMessages = "load: and loadImage:";
const char* const libraryMessages = "classesImplementing:";

bool endsWithIfFailed(const std::string& selector)
{
    return selector.size() > 9 && selector.compare(selector.size() - 9, 9, "ifFailed:") == 0;
}

bool fileUnderstands(bool classSide, const std::string& selector)
{
    if (classSide) {
        return selector == "readText:" || selector == "readBytes:" || selector == "write:to:" || selector == "open:mode:";
    }
    return selector == "readInto:" || selector == "write:" || selector == "seek:";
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
    bool isLibrary = name == "Library";
    if (!isFile && !isError && !isMode && !isLibrary) {
        return;
    }
    if (isLibrary && model_.libraryClass != nullptr) {
        return;
    }
    if ((isFile && model_.fileClass != nullptr) || (isError && model_.ioErrorEnum != nullptr) || (isMode && model_.fileModeEnum != nullptr)) {
        return;
    }
    if (Declaration declared = lookupName(name); declared && declared.constant == nullptr) {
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
    if (isLibrary) {
        ClassInfo* library = synthesizeMetaClass("Library", {{"handle", types_.int64()}});
        library->fields[0].isPublic = false;
        library->reflectLevel = ReflectLevel::none;
        model_.libraryClass = library;
        ensureIoType("IoError", nullptr);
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

// A File send that fails, fails with an IoError like any failing message (design §5.6 item 4).
const Type* Analyzer::checkFileKeyword(const KeywordSend* send, const Type* operand, const std::string& selector, const std::vector<Node*>& args)
{
    bool classSide = operand->kind == TypeKind::meta;
    const Type* result = nullptr;
    if (classSide) {
        if (selector == "readText:" || selector == "readBytes:") {
            checkArgument(args[0], types_.string());
            result = selector == "readText:" ? types_.string() : types_.arrayOf(types_.uint8());
        }
        else if (selector == "write:to:") {
            checkIoBytes(args[0], "write:to:", false);
            checkArgument(args[1], types_.string());
            result = types_.voidType();
        }
        else if (selector == "open:mode:") {
            checkArgument(args[0], types_.string());
            ensureIoType("FileMode", nullptr);
            checkArgument(args[1], model_.fileModeEnum->type);
            result = model_.fileClass->type;
        }
    }
    else if (selector == "readInto:") {
        checkIoBytes(args[0], "readInto:", true);
        result = types_.int64();
    }
    else if (selector == "write:") {
        checkIoBytes(args[0], "write:", false);
        result = types_.voidType();
    }
    else if (selector == "seek:") {
        checkArgument(args[0], types_.int64());
        result = types_.voidType();
    }
    if (result == nullptr) {
        return nullptr;
    }
    addSend(send, SendKind::ioOperation, selector, operand, result);
    noteFailure(send, selector, model_.ioErrorEnum->type);
    return result;
}

// `Library load: "plugin.dll"` and `library classesImplementing: Plugin` (design §6.9):
// loading a bob DLL at run time and finding its classes through a protocol. Loading
// acts through reflection (the classes are only known by what they conform to).
const Type* Analyzer::checkLibraryKeyword(const KeywordSend* send, const Type* receiver)
{
    if (model_.libraryClass == nullptr) {
        return nullptr;
    }
    const Type* library = model_.libraryClass->type;
    bool classSide = receiver->kind == TypeKind::meta && receiver->instance == library;
    bool instance = canonical(receiver) == library;
    if (!classSide && !instance) {
        return nullptr;
    }
    std::string selector = send->selector;
    std::vector<Node*> args = send->arguments;
    const Node* handler = nullptr;
    if (classSide && (selector == "load:ifFailed:" || selector == "loadImage:ifFailed:")) {
        selector = selector == "load:ifFailed:" ? "load:" : "loadImage:";
        handler = args.back();
        args.pop_back();
    }
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    // A hosted program loads a DLL file through the OS; a freestanding one has no files,
    // so it maps the DLL's bytes itself (design §6.9).
    if (classSide && (selector == "load:" || selector == "loadImage:")) {
        bool fromBytes = selector == "loadImage:";
        auto checkLoad = [&]() -> const Type* {
            if (fromBytes) {
                checkArgument(args[0], types_.sliceOf(types_.uint8()));
            }
            else {
                checkArgument(args[0], types_.string());
            }
            if (fromBytes != options_.freestanding) {
                error(selectorRange, "sema.platformHosted",
                      fromBytes ? "'Library loadImage:' is for freestanding programs, which have no files; a hosted program uses 'Library load: path'"
                                : "'Library load:' reads a DLL through the operating system, and a freestanding program has none; "
                                  "put the DLL file's bytes in memory and use 'Library loadImage: bytes'");
                return types_.error();
            }
            if (!noteInvokeUse(send, "'Library " + selector + "'")) {
                return types_.error();
            }
            addSend(send, SendKind::ioOperation, selector, receiver, library);
            noteFailure(send, selector, model_.ioErrorEnum->type);
            return library;
        };
        return handler != nullptr ? checkHandledSend(send, handler, selector, checkLoad) : checkLoad();
    }
    if (instance && selector == "classesImplementing:") {
        const Type* argument = check(args[0], nullptr);
        if (argument == types_.error()) {
            return types_.error();
        }
        if (argument->kind != TypeKind::meta || argument->instance == nullptr || !isClass(argument->instance) ||
            !argument->instance->classInfo->isProtocol) {
            error(args[0], "sema.typeMismatch", "'classesImplementing:' takes a protocol's name, such as 'classesImplementing: Plugin'");
            return types_.error();
        }
        const Type* result = types_.arrayOf(types_.classObject());
        addSend(send, SendKind::ioOperation, "classesImplementing:", library, result);
        model_.sends[send->id].classInfo = argument->instance->classInfo;
        return result;
    }
    for (const Node* argument : args) {
        check(argument, nullptr);
    }
    error(selectorRange, "sema.unknownMessage",
          "'Library' doesn't understand '" + send->selector + "'; it understands " + (classSide ? libraryClassMessages : libraryMessages));
    return types_.error();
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
        // The current error-return trace (design §5.6 item 4): written to standard error, or as values.
        if (selector == "writeTrace") {
            addSend(send, SendKind::ioOperation, selector, receiver, types_.voidType());
            return types_.voidType();
        }
        if (selector == "trace") {
            const Type* result = types_.arrayOf(traceStepType());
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
        addSend(send, SendKind::ioOperation, selector, model_.fileClass->type, types_.int64());
        noteFailure(send, selector, model_.ioErrorEnum->type);
        return types_.int64();
    }
    if (selector == "isOpen") {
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
    if (const Type* result = checkLibraryKeyword(send, receiver)) {
        return result;
    }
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

    const Type* operand = isFile ? model_.fileClass->type : receiver;
    if (const Type* result = checkFileKeyword(send, operand, selector, args)) {
        return result;
    }
    // `File readText: p ifFailed: { [e] … }`: readText:, handled.
    if (endsWithIfFailed(selector) && args.size() >= 2) {
        std::string prefix = selector.substr(0, selector.size() - 9);
        if (fileUnderstands(isFileClass, prefix)) {
            std::vector<Node*> head(args.begin(), args.end() - 1);
            return checkHandledSend(send, args.back(), prefix, [&]() { return checkFileKeyword(send, operand, prefix, head); });
        }
    }
    return unknown("File", isFileClass ? fileClassMessages : fileMessages);
}

}
