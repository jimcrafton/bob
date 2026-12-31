#include "builtinMessages.h"

#include "semanticModel.h"
#include "targetFeatures.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace bob::sema {

namespace {

bool isKind(const Type* type, TypeKind kind)
{
    return type->kind == kind;
}

// `File` and `Library`: classes the compiler makes.
bool isMadeClass(const Type* type, const char* name)
{
    return isClass(type) && type->classInfo->decl == nullptr && type->classInfo->name == name;
}

bool isDuration(const Type* type)
{
    return type->distinctOf != nullptr && type->name == "Duration";
}

bool isIntegerSubrange(const Type* type)
{
    return isSubrange(type) && isInteger(type->inner);
}

// What answers a number's messages: an integer subrange answers its base's.
const Type* numberOf(const Type* type)
{
    return isIntegerSubrange(type) ? type->inner : type;
}

bool isIntegerLike(const Type* type)
{
    return isInteger(numberOf(type));
}

// The core declares `hash` for integers, bool and char, and a blank has what `requires` lists. A distinct type doesn't
// answer its base's messages if that is bool.
bool isKeyBeyondCore(const Type* type)
{
    const bool inCore = isIntegerLike(type) || isKind(type, TypeKind::character) || (isKind(type, TypeKind::boolType) && type->distinctOf == nullptr);
    return canBeKey(type) && !inCore && !isBlank(type);
}

bool isRunnable(const Type* type)
{
    return isBlock(type) || isCFunction(type) || (isOptional(type) && isCFunction(type->inner));
}

bool isVectorOf(const Type* type, uint32_t bits, uint64_t lanes)
{
    return isVector(type) && type->inner->bits == bits && type->count == lanes;
}

bool isKeyed(const Type* type)
{
    return isKind(type, TypeKind::dictionary) || isKind(type, TypeKind::hashtable);
}

bool isDynamicSet(const Type* type)
{
    return isKind(type, TypeKind::set) && !isBitSet(type);
}

constexpr bool kClassSide = true;
constexpr bool kInstance = false;
constexpr bool kNamed = true;
constexpr bool kGroup = false;
constexpr bool kUnsafe = true;

std::vector<BuiltinMessage> targetMessages()
{
    std::vector<BuiltinMessage> messages{{"os", "", "TargetOs"},
                                         {"isUnix", "", "bool"},
                                         {"isApple", "", "bool"},
                                         {"architecture", "", "TargetArchitecture"},
                                         {"profile", "", "TargetProfile"},
                                         {"pointerSize", "", "int64"},
                                         {"isLittleEndian", "", "bool"},
                                         {"cacheLineSize", "", "int64"},
                                         {"vectorSize", "", "int64"},
                                         {"cLongSize", "", "int64"},
                                         {"wideCharSize", "", "int64"},
                                         {"isCCharSigned", "", "bool"}};
    for (const TargetFeature& feature : targetFeatures) {
        messages.push_back({feature.message, "", "bool"});
    }
    return messages;
}

std::vector<BuiltinMessages> makeTable()
{
    return {
        // ---- input and output, the clock, files and libraries
        {"Console", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::console); },
         {{"print:", "string", ""},
          {"printLine:", "string", ""},
          {"error:", "string", ""},
          {"readLine", "", "string?"},
          {"writeTrace", "", ""},
          {"trace", "", "array of: TraceStep"}}},
        {"Clock", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::clock); },
         {{"nanoseconds", "", "int64"}, {"wallNanoseconds", "", "int64"}, {"nanosecondsToRun:", "block", "int64"}}},
        {"File", kClassSide, kNamed, [](const Type* t) { return isMadeClass(t, "File"); },
         {{"readText:", "string", "string", false, Hosting::hosted},
          {"readBytes:", "string", "array of: uint8", false, Hosting::hosted},
          {"write:to:", "bytes; string", "", false, Hosting::hosted},
          {"open:mode:", "string; FileMode", "File", false, Hosting::hosted}}},
        {"File", kInstance, kGroup, [](const Type* t) { return isMadeClass(t, "File"); },
         {{"readInto:", "slice of: uint8", "int64"},
          {"write:", "bytes", ""},
          {"seek:", "int64", ""},
          {"size", "", "int64"},
          {"isOpen", "", "bool"},
          {"close", "", ""}}},
        {"Library", kClassSide, kNamed, [](const Type* t) { return isMadeClass(t, "Library"); },
         {{"load:", "string", "Library", false, Hosting::hosted}, {"loadImage:", "slice of: uint8", "Library", false, Hosting::freestanding}}},
        {"Library", kInstance, kGroup, [](const Type* t) { return isMadeClass(t, "Library"); },
         {{"classesImplementing:", "protocol", "array of: Class"}}},

        // ---- tasks, threads and locks
        {"Thread", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::thread); }, {{"current", "", "ThreadId"}}},
        {"executor", kClassSide, kGroup, [](const Type* t) { return isKind(t, TypeKind::executor); },
         {{"run:", "block", "T", false, Hosting::hosted, "run: { … }"},
          {"run:wakeWith:", "block; block", "T", false, Hosting::hosted, "run: { … } wakeWith: { … }"},
          {"assume:", "block", "T", false, Hosting::hosted, "assume: { … }"},
          {"runUntilStopped", "", "", false, Hosting::hosted},
          {"runPending", "", "bool", false, Hosting::hosted},
          {"stop", "", "", false, Hosting::hosted}}},
        {"Tasks", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::taskGroup); },
         {{"run:", "block", "T", false, Hosting::any, "run: { [group] … }"},
          {"run:on:", "block; TaskPool", "T", false, Hosting::any, "run: { [group] … } on: pool"}}},
        {"task group", kInstance, kGroup, [](const Type* t) { return isKind(t, TypeKind::taskGroup); },
         {{"start:", "block", "Task", false, Hosting::any, "start: { … }"},
          {"start:on:", "block; TaskPool", "Task", false, Hosting::any, "start: { … } on: pool"},
          {"start:onNewThread:", "block; ThreadOptions", "Task", false, Hosting::hosted, "start: { … } onNewThread: options"}}},
        {"TaskPool", kClassSide, kNamed, [](const Type* t) { return isTaskPool(t); },
         {{"threads:", "int64", "TaskPool", false, Hosting::any, "threads: n"}}},
        {"TaskPool", kInstance, kGroup, [](const Type* t) { return isTaskPool(t); },
         {{"start:", "block", "Task", false, Hosting::any, "start: { … }"}}},
        {"Task", kInstance, kGroup, [](const Type* t) { return isTask(t); },
         {{"wait", "", "T"}, {"wait:", "Duration", "T?"}, {"wait:ifTimedOut:", "Duration; block", "T"}, {"isDone", "", "bool"},
          {"nativeHandle", "", "uint64", true, Hosting::hosted}, {"duplicateNativeHandle", "", "NativeThread", false, Hosting::hosted}}},
        {"ThreadId", kInstance, kGroup, [](const Type* t) { return t->distinctOf != nullptr && t->name == "ThreadId"; },
         {{"nativeHandle", "", "uint64", true, Hosting::hosted, nullptr, "current"},
          {"duplicateNativeHandle", "", "NativeThread", false, Hosting::hosted, nullptr, "current"}}},
        {"NativeThread", kInstance, kGroup, [](const Type* t) { return isMadeClass(t, "NativeThread"); },
         {{"nativeHandle", "", "uint64", true, Hosting::hosted}}},
        {"Semaphore", kClassSide, kNamed, [](const Type* t) { return isSemaphore(t); },
         {{"count:", "int64", "Semaphore", false, Hosting::any, "count: n"}}},
        {"Semaphore", kInstance, kGroup, [](const Type* t) { return isSemaphore(t); },
         {{"use:", "block", "T", false, Hosting::any, "use: { … }"},
          {"acquire", "", "", false, Hosting::any, "acquire"},
          {"release", "", "", false, Hosting::any, "release"}}},
        {"Interrupts", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::interrupts); },
         {{"runDeferred", "", "int64", false, Hosting::freestanding, "runDeferred"}}},

        // ---- the machine
        {"Cpu", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::cpu); },
         {{"disableInterrupts", "", "", kUnsafe},
          {"enableInterrupts", "", "", kUnsafe},
          {"halt", "", "", kUnsafe},
          {"pause", "", ""},
          {"timestamp", "", "uint64"},
          {"cr0", "", "uint64", kUnsafe},
          {"cr2", "", "uint64", kUnsafe},
          {"cr3", "", "uint64", kUnsafe},
          {"cr4", "", "uint64", kUnsafe},
          {"cr0:", "uint64", "", kUnsafe},
          {"cr3:", "uint64", "", kUnsafe},
          {"cr4:", "uint64", "", kUnsafe},
          {"readMsr:", "uint32", "uint64", kUnsafe},
          {"writeMsr:value:", "uint32; uint64", "", kUnsafe},
          {"invalidatePage:", "uint64", "", kUnsafe},
          {"loadGdt:limit:", "uint64; uint16", "", kUnsafe},
          {"loadIdt:limit:", "uint64; uint16", "", kUnsafe},
          {"cpuid:", "uint32", "CpuidResult"},
          {"cpuid:subleaf:", "uint32; uint32", "CpuidResult"},
          {"codeSegment", "", "uint64"}}},
        {"Target", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::target); }, targetMessages()},
        {"port", kInstance, kGroup, [](const Type* t) { return isPort(t); },
         {{"contents", "", "T", kUnsafe},
          {"contents:=", "T", "", kUnsafe},
          {"advancedBy:", "int64", "Self", kUnsafe},
          {"asPort", "", "port", kUnsafe},
          {"asPort:", "type", "port", kUnsafe},
          {"asUInt16", "", "uint16"}}},
        {"pointer", kInstance, kGroup, [](const Type* t) { return isPointer(t); },
         {{"contents", "", "T", kUnsafe},
          {"contents:=", "T", "", kUnsafe},
          {"advancedBy:", "int64", "Self", kUnsafe},
          {"slice:", "int64", "slice of: T", kUnsafe},
          {"asPointer", "", "pointer", kUnsafe},
          {"asPointer:", "type", "pointer", kUnsafe},
          {"asUIntPtr", "", "uint64"}}},
        {"slice", kInstance, kGroup, [](const Type* t) { return isSlice(t); },
         {{"count", "", "int64"}, {"isEmpty", "", "bool"}, {"at:", "int64", "T"}, {"at:put:", "int64; T", ""}, {"swap:with:", "int64; int64", ""}}},

        // ---- strings and characters
        {"string", kClassSide, kNamed, [](const Type* t) { return isString(t); },
         {{"fromUtf8:", "array of: uint8", "string?"},
          {"fromUtf8Lossy:", "array of: uint8", "string"},
          {"fromUtf16:", "pointer to: uint16", "string", kUnsafe},
          {"fromUtf16:count:", "pointer to: uint16; int64", "string", kUnsafe},
          {"fromCString:", "pointer to: uint8", "string", kUnsafe},
          {"fromCString:count:", "pointer to: uint8; int64", "string", kUnsafe}}},
        {"string", kInstance, kGroup, [](const Type* t) { return isString(t); },
         {{"bytes", "", "string bytes"},
          {"codepoints", "", "string codepoints"},
          {"graphemes", "", "string graphemes"},
          {"isEmpty", "", "bool"},
          {"utf16Count", "", "int64"},
          {"toUtf8", "", "array of: uint8"},
          {"startsWith:", "string", "bool"},
          {"endsWith:", "string", "bool"},
          {"includesSubstring:", "string", "bool"},
          {"utf16Into:", "slice of: uint16", "int64"},
          {"split:", "string", "array of: string"},
          {"join:", "array of: string", "string"}}},
        {"string view", kInstance, kGroup, [](const Type* t) { return isStringView(t); }, {{"count", "", "int64"}, {"do:", "block", ""}}},
        {"string bytes", kInstance, kGroup, [](const Type* t) { return isStringView(t) && t->count == 0; }, {{"at:", "int64", "uint8"}}},

        // ---- containers
        {"container", kInstance, kGroup,
         [](const Type* t) { return isDynamicContainer(t) || isKind(t, TypeKind::fixedArray) || isDynamicSet(t); },
         {{"count", "", "int64"}, {"isEmpty", "", "bool"}, {"do:", "block", ""}}},
        {"array", kInstance, kGroup, [](const Type* t) { return isKind(t, TypeKind::array); },
         {{"first", "", "T"},
          {"last", "", "T"},
          {"removeLast", "", "T"},
          {"at:", "int64", "T"},
          {"at:put:", "int64; T", ""},
          {"swap:with:", "int64; int64", ""},
          {"add:", "T", ""},
          {"includes:", "T", "bool"}}},
        {"fixed array", kInstance, kGroup, [](const Type* t) { return isKind(t, TypeKind::fixedArray); },
         {{"at:", "K", "T"}, {"at:put:", "K; T", ""}, {"swap:with:", "K; K", ""}}},
        {"dictionary or hashtable", kInstance, kGroup, isKeyed,
         {{"keys", "", "array of: K"},
          {"values", "", "array of: T"},
          {"at:", "K", "T?"},
          {"at:ifAbsent:", "K; block", "T"},
          {"at:put:", "K; T", ""},
          {"includesKey:", "K", "bool"},
          {"removeKey:", "K", ""},
          {"keysDo:", "block", ""},
          {"keysAndValuesDo:", "block", ""}}},
        {"set", kInstance, kGroup, [](const Type* t) { return isKind(t, TypeKind::set); },
         {{"includes:", "T", "bool"}, {"add:", "T", ""}, {"remove:", "T", ""}}},
        {"set of an enum", kInstance, kGroup, [](const Type* t) { return isBitSet(t); },
         {{"count", "", "int32"}, {"isEmpty", "", "bool"}, {"value", "", "raw"}}},
        {"set of an enum", kClassSide, kGroup, [](const Type* t) { return isBitSet(t); }, {{"fromValue:", "raw", "Self?"}}},

        // ---- enums, subranges, distinct types and handles
        {"enum", kClassSide, kGroup, [](const Type* t) { return isOrdinal(t) || isIntegerSubrange(t); },
         {{"first", "", "Self"}, {"last", "", "Self"}, {"fromValue:", "raw", "Self?"}, {"do:", "block", ""}}},
        {"enum", kClassSide, kGroup, [](const Type* t) { return isEnum(t) || isPayloadEnum(t); }, {{"count", "", "int32"}}},
        {"subrange", kClassSide, kGroup, [](const Type* t) { return isSubrange(t); }, {{"count", "", "int64"}, {"size", "", "int64"}}},
        {"enum", kInstance, kGroup, [](const Type* t) { return isOrdinal(t); },
         {{"value", "", "raw"}, {"ordinal", "", "int32"}, {"succ", "", "Self"}, {"pred", "", "Self"}, {"incr", "", ""}, {"decr", "", ""}}},
        {"enum", kInstance, kGroup, [](const Type* t) { return isOrdinal(t) || isPayloadEnum(t); }, {{"name", "", "string"}}},
        {"enum with payloads", kInstance, kGroup, [](const Type* t) { return isPayloadEnum(t); }, {{"is:", "member", "bool"}}},
        {"distinct type or handle", kClassSide, kGroup,
         [](const Type* t) { return (t->distinctOf != nullptr && !isDuration(t)) || isOpaque(t) || isCFunction(t); },
         {{"fromValue:", "raw", "Self"}}},
        {"distinct type, subrange or handle", kInstance, kGroup,
         [](const Type* t) { return t->distinctOf != nullptr || isIntegerSubrange(t) || isOpaque(t); },
         {{"value", "", "raw"}}},
        {"Duration", kInstance, kGroup, isDuration, {{"asNanoseconds", "", "int64"}}},

        // ---- integers, beyond what src/core/scalar.bob declares
        {"integer", kInstance, kGroup, isIntegerLike, {{"to:do:", "Self; block", ""}, {"timesRepeat:", "block", ""}}},
        {"integer", kInstance, kGroup, isIntegerLike, {{"asPort", "", "port", kUnsafe}, {"asPort:", "type", "port", kUnsafe}}},
        {"address", kInstance, kGroup, [](const Type* t) { return isIntegerLike(t) && numberOf(t)->bits == 64 && !numberOf(t)->isSigned; },
         {{"asPointer", "", "pointer", kUnsafe}}},

        // ---- vectors
        {"real64x2", kClassSide, kNamed, [](const Type* t) { return isVectorOf(t, 64, 2); }, {{"all:", "T", "Self"}, {"x:y:", "T; T", "Self"}}},
        {"real64x4", kClassSide, kNamed, [](const Type* t) { return isVectorOf(t, 64, 4); },
         {{"all:", "T", "Self"}, {"x:y:z:w:", "T; T; T; T", "Self"}, {"low:high:", "real64x2; real64x2", "Self"}}},
        {"real32x4", kClassSide, kNamed, [](const Type* t) { return isVectorOf(t, 32, 4); },
         {{"all:", "T", "Self"}, {"x:y:z:w:", "T; T; T; T", "Self"}}},
        {"real32x8", kClassSide, kNamed, [](const Type* t) { return isVectorOf(t, 32, 8); },
         {{"all:", "T", "Self"}, {"low:high:", "real32x4; real32x4", "Self"}}},
        {"vector", kInstance, kGroup, [](const Type* t) { return isVector(t); }, {{"x", "", "T"}, {"y", "", "T"}}},
        {"vector", kInstance, kGroup, [](const Type* t) { return isVector(t) && t->count >= 4; }, {{"z", "", "T"}, {"w", "", "T"}}},
        {"vector", kInstance, kGroup, [](const Type* t) { return isVector(t); },
         {{"at:", "int64", "T"},
          {"negated", "", "Self"},
          {"abs", "", "Self"},
          {"sqrt", "", "Self"},
          {"reciprocalSqrtEstimate", "", "Self"},
          {"sum", "", "T"},
          {"min:", "Self", "Self"},
          {"max:", "Self", "Self"}}},
        {"vector with halves", kInstance, kGroup, [](const Type* t) { return isVectorOf(t, 64, 4) || isVectorOf(t, 32, 8); },
         {{"low", "", "half"}, {"high", "", "half"}}},
        {"real64x4", kInstance, kGroup, [](const Type* t) { return isVectorOf(t, 64, 4); }, {{"asReal32x4", "", "real32x4"}}},
        {"real32x4", kInstance, kGroup, [](const Type* t) { return isVectorOf(t, 32, 4); }, {{"asReal64x4", "", "real64x4"}}},

        // ---- optionals, blocks and classes as values
        {"optional", kInstance, kGroup, [](const Type* t) { return isOptional(t); },
         {{"ifNil:", "block", "T"},
          {"ifNotNil:", "block", "T"},
          {"ifNil:ifNotNil:", "block; block", "T"},
          {"ifNotNil:ifNil:", "block; block", "T"}}},
        {"block", kInstance, kGroup,
         [](const Type* t) { return isRunnable(t) && (isOptional(t) ? canonical(t->inner) : t)->params.empty(); }, {{"run", "", "T"}}},
        {"block", kInstance, kGroup,
         [](const Type* t) { return isRunnable(t) && !(isOptional(t) ? canonical(t->inner) : t)->params.empty(); }, {{"run:", "arguments", "T"}}},
        {"block", kInstance, kGroup, [](const Type* t) { return isBlock(t) && t->params.empty(); },
         {{"start", "", "Task", false, Hosting::any, nullptr, "}"}, {"startOnNewThread", "", "Task", false, Hosting::any, nullptr, "}"},
          {"startOnNewThread:", "ThreadOptions", "Task", false, Hosting::hosted, nullptr, "}"}}},
        {"Class", kClassSide, kNamed, [](const Type* t) { return isKind(t, TypeKind::classObject); }, {{"named:", "string", "Class?"}}},
        {"Class", kInstance, kGroup, [](const Type* t) { return isKind(t, TypeKind::classObject); },
         {{"name", "", "string"},
          {"qualifiedName", "", "string"},
          {"superclass", "", "Class?"},
          {"fields", "", "array of: FieldMeta"},
          {"messages", "", "array of: MessageMeta"},
          {"protocols", "", "array of: string"},
          {"new", "", "T"},
          {"get:of:", "string; object", "T"},
          {"set:of:to:", "string; object; value", ""},
          {"perform:on:", "string; object", "T"},
          {"isKindOf:", "Class", "bool"},
          {"respondsTo:", "string", "bool"}}},
        {"compiler", kInstance, kGroup, [](const Type* t) { return isKind(t, TypeKind::compilerObject); },
         {{"error:", "string", ""}, {"warning:", "string", ""}, {"note:", "string", ""}}},

        {"printable value", kInstance, kGroup, [](const Type* t) { return isPrintable(t); }, {{"printString", "", "string"}}},
        {"value that can be a key", kInstance, kGroup, isKeyBeyondCore, {{"hash", "", "uint64"}}},
    };
}

const std::vector<BuiltinMessage>& atomicMessages()
{
    static const std::vector<BuiltinMessage> messages{
        {"exchange:", "Self", "Self"}, {"compare:swap:", "Self; Self", "bool"}, {"add:", "Self", "Self"}, {"subtract:", "Self", "Self"}};
    return messages;
}

const std::vector<BuiltinMessage>& lockMessages()
{
    static const std::vector<BuiltinMessage> messages{{"use:", "block", "T"}, {"waitUntil:then:", "block; block", "T"}};
    return messages;
}

const Type* rawTypeOf(const Type* type)
{
    if (type->distinctOf != nullptr) {
        return type->distinctOf;
    }
    return isSubrange(type) && isInteger(type->inner) ? type->inner : nullptr;
}

// One word of a table entry's type text, as `receiver` has it.
std::string typeWord(const std::string& word, const Type* receiver)
{
    if (word == "Self") {
        return typeName(receiver);
    }
    if (word == "T") {
        const Type* runnable = isOptional(receiver) && isCFunction(receiver->inner) ? canonical(receiver->inner) : receiver;
        const Type* own = isBlock(runnable) || isCFunction(runnable) ? runnable->result : runnable->inner;
        return own != nullptr ? typeName(own) : "value";
    }
    if (word == "K") {
        return receiver->kind == TypeKind::dictionary ? "string" : receiver->key != nullptr ? typeName(receiver->key) : "key";
    }
    if (word == "raw") {
        if (receiver->enumInfo != nullptr && receiver->enumInfo->storage != nullptr) {
            return typeName(receiver->enumInfo->storage);
        }
        if (const Type* raw = rawTypeOf(receiver)) {
            return typeName(raw);
        }
        return "uint" + std::to_string(receiver->bits != 0 ? receiver->bits : 64);
    }
    if (word == "half" && receiver->inner != nullptr) {
        return typeName(receiver->inner) + "x" + std::to_string(receiver->count / 2);
    }
    return word;
}

std::string typeText(const std::string& text, const Type* receiver)
{
    std::string result;
    std::string word;
    for (const char c : text + ' ') {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            word += c;
            continue;
        }
        result += word.empty() ? "" : typeWord(word, receiver);
        word.clear();
        result += c;
    }
    result.pop_back();
    return result;
}

const Type* receiverOf(const Type* receiver, bool& classSide)
{
    receiver = canonical(receiver);
    classSide = receiver->kind == TypeKind::meta;
    return classSide && receiver->instance != nullptr ? canonical(receiver->instance) : receiver;
}

}

const std::vector<BuiltinMessages>& builtinMessageTable()
{
    static const std::vector<BuiltinMessages> table = makeTable();
    return table;
}

std::vector<const BuiltinMessage*> builtinMessagesOf(const Type* type, bool classSide)
{
    std::vector<const BuiltinMessage*> result;
    if (type == nullptr) {
        return result;
    }
    type = canonical(type);
    if (type->kind == TypeKind::meta || type->kind == TypeKind::error) {
        return result;
    }
    for (const BuiltinMessages& group : builtinMessageTable()) {
        if (group.classSide != classSide || !group.isReceiver(type)) {
            continue;
        }
        for (const BuiltinMessage& message : group.messages) {
            result.push_back(&message);
        }
    }
    return result;
}

std::vector<const BuiltinMessage*> builtinMessagesOf(const FieldInfo& field)
{
    std::vector<const BuiltinMessage*> result;
    const bool isLock = field.isMutex || field.isSpinLock;
    if (!field.isAtomic && !isLock) {
        return result;
    }
    for (const BuiltinMessage& message : isLock ? lockMessages() : atomicMessages()) {
        const std::string selector = message.selector;
        const bool needsInteger = selector == "add:" || selector == "subtract:";
        if ((needsInteger && !isInteger(canonical(field.type))) || (field.isSpinLock && selector == "waitUntil:then:")) {
            continue;
        }
        result.push_back(&message);
    }
    return result;
}

const BuiltinMessage* builtinMessage(const Type* type, bool classSide, const std::string& selector)
{
    for (const BuiltinMessage* message : builtinMessagesOf(type, classSide)) {
        if (selector == message->selector) {
            return message;
        }
    }
    return nullptr;
}

std::vector<const BuiltinMessage*> builtinMessagesOf(const Type* receiver)
{
    bool classSide = false;
    const Type* type = receiverOf(receiver, classSide);
    return builtinMessagesOf(type, classSide);
}

const BuiltinMessage* builtinMessage(const Type* receiver, const std::string& selector)
{
    bool classSide = false;
    const Type* type = receiverOf(receiver, classSide);
    return builtinMessage(type, classSide, selector);
}

std::string understoodMessages(const Type* receiver)
{
    std::string result;
    const std::vector<const BuiltinMessage*> messages = builtinMessagesOf(receiver);
    for (size_t i = 0; i < messages.size(); ++i) {
        std::string text = messages[i]->selector;
        if (messages[i]->example != nullptr) {
            text = "'" + std::string(messages[i]->example) + "'";
        }
        else if (text.size() > 2 && text.compare(text.size() - 2, 2, ":=") == 0) {
            text.insert(text.size() - 2, " ");
        }
        result += (i == 0 ? "" : i + 1 == messages.size() ? " and " : ", ") + text;
    }
    return result;
}

std::vector<std::string> parameterTypes(const BuiltinMessage& message, const Type* receiver)
{
    bool classSide = false;
    const Type* type = receiverOf(receiver, classSide);
    std::vector<std::string> result;
    std::string rest = message.parameters;
    while (!rest.empty()) {
        const size_t end = rest.find("; ");
        result.push_back(typeText(rest.substr(0, end), type));
        rest = end == std::string::npos ? std::string() : rest.substr(end + 2);
    }
    return result;
}

std::string resultType(const BuiltinMessage& message, const Type* receiver)
{
    bool classSide = false;
    const Type* type = receiverOf(receiver, classSide);
    const std::string text = typeText(message.result, type);
    return text == "void" ? std::string() : text;
}

std::vector<std::string> builtinReceiverNames(bool freestanding)
{
    const Hosting other = freestanding ? Hosting::hosted : Hosting::freestanding;
    // The built-in enums: their members are their class side.
    std::set<std::string> names{"IoError", "TargetArchitecture", "TargetOs", "TargetProfile"};
    if (!freestanding) {
        names.insert({"FileMode", "ThreadOptions", "ThreadPriority", "ComApartment"});
    }
    for (const BuiltinMessages& group : builtinMessageTable()) {
        const bool usable = std::any_of(group.messages.begin(), group.messages.end(),
                                        [other](const BuiltinMessage& message) { return message.hosting != other; });
        if (group.isNamedType && usable) {
            names.insert(group.name);
        }
    }
    return std::vector<std::string>(names.begin(), names.end());
}

}
