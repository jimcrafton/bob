#pragma once

#include "ast/ast.h"
#include "nodeMap.h"
#include "parser/parser.h"
#include "source/sourceFile.h"
#include "types.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bob::sema {

enum class OverflowMode : uint8_t {
    trap,
    wrap,
    saturate,
};

struct ClassInfo;
struct MessageInfo;
struct ModuleInfo;

// Where a declaration comes from: `module` is null for the unit being compiled,
// otherwise the imported module (design §11.5). `exported` marks the unit's own
// declarations in its `interface { }` section.
struct GenericCopy;

struct Origin {
    const ModuleInfo* module = nullptr;
    bool exported = false;
    // The namespace path inside the unit ("net.http"), empty at unit level (design §11.5a).
    std::string space;
    // Set for a class made from a generic one: what its blanks mean in its code. Its code is compiled in
    // this unit, so `module` is null even when the generic block is another module's (homeOf).
    const GenericCopy* copy = nullptr;
};

// The module whose source a declaration is written in; null for the unit being compiled.
const ModuleInfo* homeOf(const Origin& origin);

// How a field or variable holds a class reference (design §6.1).
enum class Ownership : uint8_t {
    strong,
    // `@[weak]`: doesn't keep the object alive and reads as nil once it's destroyed (type `C?`).
    weak,
    // `@[unowned]`: doesn't keep the object alive; reading it once the object is destroyed traps.
    unowned,
};

// What a class emits for reflection (design §9); each level includes the ones before.
enum class ReflectLevel : uint8_t {
    none,
    identity,
    introspect,
    invoke,
};

const char* reflectLevelName(ReflectLevel level);
bool parseReflectLevel(std::string_view name, ReflectLevel& level);

struct FieldInfo {
    std::string name;
    const Type* type = nullptr;
    Ownership ownership = Ownership::strong;
    uint32_t index = 0;
    const ast::FieldDecl* decl = nullptr;
    // Class fields only: declaring class, visibility, initializer run by `new`.
    const ClassInfo* owner = nullptr;
    bool isPublic = true;
    // In `readable { }`: public to read, but only what may use a private field changes it.
    bool onlyReadable = false;
    const ast::Node* initializer = nullptr;
    // A non-optional class field with no initializer: default-constructed when its
    // class allows it, otherwise `required` (a constructor message must pass it).
    bool constructsDefault = false;
    bool required = false;
    // Record fields: `@[align: n]`, the least alignment of the field's offset (0 = its natural one).
    uint64_t align = 0;
    // Record fields: `@[bits: n]`, a bit-field n bits wide (0 = an ordinary field). Bit-fields
    // share a storage unit of their type's size, MSVC style: `bitOffset` is where this one starts
    // in it, and `continuesUnit` says it's in the unit the previous field opened.
    uint32_t bitWidth = 0;
    uint32_t bitOffset = 0;
    bool continuesUnit = false;
    // Class fields (design §10.4 decision 7): `@[atomic]` (every access is atomic, plus
    // add:/subtract:/exchange:/compare:swap:) and `@[mutex]` (a lock stored before the
    // value, which is reached only inside `use:` / `waitUntil:then:`).
    bool isAtomic = false;
    bool isMutex = false;
    // `@[spinLock]` (design §6.8 decision 8): plain data shared with interrupt handlers,
    // reached only inside `use:`, which turns interrupts off; a lock word sits before it.
    bool isSpinLock = false;
    // The work item of a @[deferred] message ("deferred <selector>"): not a source field,
    // so interfaces, constructors and the shareable rules leave it out.
    bool isHidden = false;
    // Set when it's really a `@[threadLocal]` variable: `owner` is then
    // SemanticModel::threadLocalOwner and there is no `decl`.
    const struct ThreadLocalInfo* threadLocal = nullptr;
};

struct RecordInfo {
    Origin origin;
    std::string name;
    std::vector<FieldInfo> fields;
    bool packed = false;
    // `@[union]`: every field starts at offset 0 (C's union); reading one needs unsafe.
    bool isUnion = false;
    // `@[align: n]` on the record: its least alignment (0 = the natural one); the size rounds up to it.
    uint64_t align = 0;
    // A tuple type (design §3.6, D1): anonymous, structural, owned by the TypeTable, never in
    // `records`. Its fields are the elements, named by their labels or "0", "1", … when unnamed,
    // and may hold references.
    bool isTuple = false;
    bool labelled = false;
    const ast::RecordDecl* decl = nullptr;
    Type* type = nullptr;
    bool resolved = false;
    bool resolving = false;

    const FieldInfo* field(std::string_view fieldName) const;
    std::string constructorSelector() const;
};

struct BlockInfo;

struct LocalInfo {
    std::string name;
    const Type* type = nullptr;
    Ownership ownership = Ownership::strong;
    const ast::Node* decl = nullptr;
    // Where its name is written in the declaration; empty for `self` and hidden locals.
    SourceRange nameRange;
    bool isParameter = false;
    bool readOnly = false;
    // The `[e]` of an `error` section or a `defer ifFailed`, whose `case` can name types.
    bool isCaughtError = false;
    // The `[v]` of a @[mutex] or @[spinLock] field's `use:`: the field's own storage.
    bool isLockedValue = false;
    uint32_t index = 0;
    // The block function that owns this variable's storage; null = the message itself.
    const BlockInfo* owner = nullptr;
    // Some block captures it by reference (loads of references are then retained).
    bool captured = false;
    // The `self` of a @[mutating] message: its storage is the caller's, passed by address.
    bool byAddress = false;
    // The statement list (or for loop) whose end releases it; null = the message's own scope.
    const void* scope = nullptr;
    // `@[align: n] buffer: …;`: the least alignment of the variable's storage (0 = its type's).
    uint64_t align = 0;
};

// A block literal. Inlined blocks (literal arguments of ifTrue:, to:do:, ...)
// run in the enclosing function and own no variables. Other blocks compile to
// their own function and reach captured variables through an environment
// (capture by reference): a stack record when the block doesn't outlive its
// frame (SemanticModel::stackBlocks), otherwise a heap closure.
struct BlockInfo {
    const ast::BlockLiteral* node = nullptr;
    const Type* type = nullptr;
    bool inlined = false;
    const BlockInfo* parent = nullptr;
    std::vector<LocalInfo*> params;
    std::vector<LocalInfo*> locals;
    std::vector<const LocalInfo*> captures;
    std::string symbolName;
};

struct MessageInfo {
    Origin origin;
    // Declared in an imported interface: no body here, the code is in its library.
    bool imported = false;
    std::string selector;
    std::vector<LocalInfo*> params;
    std::vector<LocalInfo*> locals;
    const Type* returnType = nullptr;
    const ast::MessageDecl* decl = nullptr;
    std::string symbolName;
    OverflowMode overflow = OverflowMode::trap;
    bool isMain = false;
    // The core's `@[intrinsic: "int.add"]`: the compiler makes the code of each send itself.
    const struct Intrinsic* intrinsic = nullptr;
    // `@[async]` (design §10.4 stage 3): a send runs the body on another thread and
    // answers `Task of: returnType`. Only for class-side messages and value receivers.
    bool isAsync = false;
    // `@[runsOn: ui]`: the body runs only on that executor's thread.
    const struct ExecutorInfo* executor = nullptr;
    // `@[override]`: replaces a superclass's message or a protocol's default.
    bool isOverride = false;
    // Another module's subclass may override it: `@[open]`, or in an open class an abstract message or an override of an open one.
    bool isOpen = false;
    // An open message or one it overrides: subclasses in other modules run its contract.
    bool contractElsewhere = false;
    // `@[mutating]` on an extension message of a value type: `self` is the caller's variable or field.
    bool isMutating = false;
    // Added by `extends T` to a type other than a class of the same unit (owner is null then).
    const struct ExtensionInfo* extension = nullptr;

    // Class messages. Instance messages take (self, params...);
    // class-side (@[static]) messages take only their params.
    ClassInfo* owner = nullptr;
    bool isInstance = false;
    bool isProtocolDefault = false;
    // A protocol's message without a default, or a class's without a body (an abstract message).
    bool isRequired = false;
    // Declared in `private { }` (design §4.3): sendable only to self or super, from the class's own code.
    bool isPrivate = false;
    // The receiver. For a class-side message, the class it's sent to (a `Class`), passed as a hidden
    // first argument; null for a C function, an interrupt handler and a unit's or an extension's one.
    LocalInfo* self = nullptr;
    // What a class-side message does with that class: messages sent to `self` and `super`, and the
    // fields it gives when it constructs one. Decides which subclasses can use it (findUnbuildable).
    // The superclass's class-side message this one overrides; null too when the signatures differ,
    // which replaces it for this class and those below.
    const MessageInfo* overridden = nullptr;
    std::vector<std::string> selfSends;
    std::vector<const MessageInfo*> superSends;
    std::vector<std::vector<const FieldInfo*>> selfBuilds;
    // It uses `self`, the class, as a value: not possible when that's an abstract class.
    bool selfAsValue = false;
    // `msg init { }`: run automatically after construction (superclass first); not sendable.
    bool isInit = false;
    // `msg destroy { }`: run by the generated destroy function (subclass first) before fields are released; not sendable.
    bool isDestroy = false;
    // The generated `copy` (no declaration): a shallow copy, then `init`.
    bool isCopy = false;
    // A @[shareable] class's generated `copy` that would share this field, which
    // isn't shareable, between the copy and the original: it traps instead.
    // The generated `copy` of a class whose chain has a `destroy`, reached through a base
    // class without one: it traps (the class that has the destroy).
    const ClassInfo* copyDestroys = nullptr;
    const FieldInfo* copyShares = nullptr;
    // A field's generated getter or setter (`count`, `count:=`), made a message when it
    // satisfies a protocol requirement: a plain load or store of this field.
    const FieldInfo* accessorField = nullptr;
    // Generated rather than declared: no declaration, not written to interfaces.
    bool isGenerated() const { return isCopy || accessorField != nullptr; }
    // `@[deferred]` (design §6.8 decision 8): sending it queues the object's work item
    // (at most once until it runs); `Interrupts runDeferred` runs it.
    bool isDeferred = false;
    // The hidden message that makes this variable's first value on each thread.
    const struct ThreadLocalInfo* threadLocal = nullptr;
    // `@[compiletime] msg`: callable only from compile-time code; not in the program.
    bool compileTimeOnly = false;
    // `@[extern: "C"]` (design §6.6): class-side, C types only, the C ABI under `cSymbol`.
    // Without a body it imports that C function (calls need unsafe); with one it is
    // also exported under that name.
    bool externC = false;
    bool externImport = false;
    std::string cSymbol;
    // An import's `string`/`string?` parameters reach C as NUL-terminated temporaries in
    // this encoding (`@[strings: utf16]`; UTF-8 otherwise), nil as null (design §6.9 step 2).
    bool cStringsUtf16 = false;
    // `@[extern: "C", variadic: n]`: an import of a C variadic function; the first n
    // parameters are its fixed ones, the rest go as variadic arguments (-1: not variadic).
    int cVariadicFixed = -1;
    // `@[interrupt]` / `@[interrupt: n]` (design §6.8): class-side, entered only through
    // its compiler-generated stub; params are `frame:` and, when vector n pushes one, `errorCode:`.
    bool isInterrupt = false;
    int interruptVector = -1;
    // `@[noalloc]` (proposals §1): running it never allocates and touches no reference
    // count. Written on it, its class or its unit, required by a protocol message or an
    // overridden one, or implied (@[interrupt], Platform hooks); analyzerEffects.cpp proves
    // it. An imported or C message is trusted.
    bool noalloc = false;
    // The effect analysis, for every message with a body: whether running it may allocate,
    // given blocks that don't (allocationReasonOf says where, as "a → b: what"), and which
    // block parameters it runs during the call (pass-through, proposals §1.9).
    bool mayAllocate = false;
    std::string allocationReason;
    std::vector<bool> runsBlockParam;
    // What the body uses directly, for ordering compile-time evaluation
    // (filled during checking; vtable and protocol sends list their target).
    std::vector<const MessageInfo*> calls;
    std::vector<const ClassInfo*> constructs;
    std::vector<struct ConstantInfo*> constantsUsed;
    std::vector<struct CompileTimeItem*> itemsUsed;
    // Escape summary (analyzerEscape.cpp): whether the message may keep `self` or a
    // parameter beyond the call (store it in a field or container, return it ...).
    bool selfEscapes = false;
    std::vector<bool> paramEscapes;
    // Which parameters it stores in its receiver, or in something the receiver holds (analyzerKeptBlocks.cpp).
    std::vector<bool> paramHeld;
    // Error handling (design §5.6 item 4): what the message fails with (inferred from
    // its `fail` statements; null when it can't fail) and where it first does.
    // A failing message takes a hidden last parameter, the caller's failure slot.
    const Type* failureType = nullptr;
    const ast::Node* failureSite = nullptr;
    // Written, not inferred: `@[fails: T]` on any message, a protocol message without one
    // (it can't fail), or an imported message's interface.
    bool failureFixed = false;
    // `@[fails: T]` on a message whose failure would otherwise be inferred.
    bool declaresFailure() const;
    // What its calling convention carries: the hidden slot is there when this is set.
    // A message, its overrides and the protocol messages it implements share one, so a
    // non-failing override of a failing message still takes the slot.
    const Type* slotFailureType = nullptr;
    // The `error { [e] … }` section: what reaches it, and the local holding it.
    // The body can fail with several types (`sectionErrors`); with more than one,
    // `sectionErrorType` is a hidden payload enum with a member for each (isErrorUnion).
    const ast::ErrorSection* errorSection = nullptr;
    std::vector<const Type*> sectionErrors;
    const Type* sectionErrorType = nullptr;
    LocalInfo* errorLocal = nullptr;
    // Contracts (design §5.6 item 3): the `pre`/`post` sections, whether each is compiled
    // (a guard always is; a plain one unless contracts are off), and post's `[result]`.
    // A compiled post also runs the pre's statements, for its locals.
    const ast::ContractSection* pre = nullptr;
    const ast::ContractSection* post = nullptr;
    bool preActive = false;
    bool postActive = false;
    LocalInfo* resultLocal = nullptr;
    // A protocol's or an abstract message with only pre/post: every implementation runs the contract.
    bool contractOnly = false;
    // A guard in its contract can fail, so every message running the contract can.
    bool contractFails = false;
    // The protocol messages and overridden messages whose contracts this one runs,
    // outermost first; each is checked inside this message's function (design §5.6 item 3, decision 6).
    std::vector<const MessageInfo*> inheritedContracts;
    // How other modules run the contract (decision 6, codegenContracts.cpp): the unit that
    // writes it also compiles its pre and post into functions of their own, `<symbol>.pre`,
    // `.post` and `.drop`; pre's locals live in a frame the caller provides. An imported
    // message has these from its interface.
    bool exportedPre = false;
    bool exportedPost = false;
    std::vector<const LocalInfo*> frameLocals;
    std::vector<uint64_t> frameOffsets;
    uint64_t frameSize = 0;
    uint64_t frameAlign = 1;
};

// The subclasses a module keeps in its implementation section, as its interface describes them.
struct HiddenSubclasses {
    // Why a message can't be sent to a `Class of: C`: `className` constructs without `missing`,
    // or, when that's empty, has a message of its own with other types.
    struct Refusal {
        std::string className;
        std::string missing;
    };

    bool any = false;
    // The selectors one of them overrides, on each side.
    std::set<std::string> messages;
    std::set<std::string> classMessages;
    // By class-side selector; "*" is every constructor message.
    std::map<std::string, Refusal> refused;
};

struct ClassInfo {
    Origin origin;
    // The unit that declares it, and its namespace path if any: symbols are
    // `bob.<unit>[.<namespace>].<Class>...`, reflection's qualifiedName is `<unitName>.<Class>`.
    std::string unitName;
    std::string name;
    const ast::ClassDecl* decl = nullptr;
    // For a blank with a class, `requires M: View { … }`, while its block is checked: `M` as a class that inherits
    // `View` and may be any that does. Each such blank has its own number; 0 for real classes.
    uint64_t blankNumber = 0;
    bool isProtocol = false;
    // Made from a generic block in a module's interface, of types every importer can see: each unit that
    // uses it compiles the same class, and the linker keeps one.
    bool isShared = false;
    // `@[open]`: other modules may inherit it, so it can have subclasses nobody here sees.
    bool isOpen = false;
    // The open class at or below this one, if any.
    const ClassInfo* openBelow = nullptr;
    // `@[shareable]` (design §10.4 decision 6), written or inherited: its messages run one
    // at a time, and outside sends take the object's turn. `extensionsInside`: imported
    // extensions run inside that turn too.
    bool isShareable = false;
    bool extensionsInside = false;
    // `@[runsOn: ui]`, written or inherited: only that executor's thread uses its objects.
    const struct ExecutorInfo* executor = nullptr;
    // Every field, inherited ones too, is @[atomic] or @[mutex] (at least one): shareable
    // without turns, its messages run on many tasks at once (design §10.4 decision 7).
    bool isSynchronized = false;
    // The default for its messages: `@[noalloc]` / `@[allocates]` on the class, else the unit's.
    bool noalloc = false;
    // After the unit default and the build cap; an imported class keeps its module's.
    ReflectLevel reflectLevel = ReflectLevel::introspect;
    ClassInfo* superclass = nullptr;
    std::vector<ClassInfo*> protocols;
    std::vector<ClassInfo*> subclasses;
    std::vector<FieldInfo> fields;
    // Own instance messages (including protocol defaults adopted here), in order.
    std::vector<MessageInfo*> methodList;
    std::unordered_map<std::string, MessageInfo*> methods;
    std::unordered_map<std::string, MessageInfo*> classMethods;
    // Its own class-side messages, in order, and their slots in the class table: inherited first.
    std::vector<MessageInfo*> classMethodList;
    std::vector<std::string> classSlots;
    // Class-side messages that would construct one without a field it requires: selector to the fields missing.
    std::map<std::string, std::string> unbuildable;
    // What an importer has to know about the subclasses its interface doesn't show.
    HiddenSubclasses hidden;
    // Vtable slots: inherited slots first, then one per new selector.
    std::vector<std::string> slotSelectors;
    std::vector<const MessageInfo*> vtable;
    // Context for field initializers, which run when an object is constructed.
    MessageInfo* initializer = nullptr;
    MessageInfo* initMessage = nullptr;
    MessageInfo* destroyMessage = nullptr;
    // This class or an ancestor declares `destroy`: it gets no generated `copy`.
    const ClassInfo* destroyingClass() const;
    // `x: C;` can construct one with every field defaulted (no required fields).
    bool defaultable = false;
    int defaultState = 0;
    Type* type = nullptr;
    // `Class of: ` this class.
    const Type* classValue = nullptr;
    bool resolved = false;
    bool resolving = false;

    bool hasSubclasses() const { return !subclasses.empty() || hidden.any || openBelow != nullptr; }
    // A subclass in another module may have its own `target`; every class has its own `copy`.
    bool isReplacedElsewhere(const MessageInfo* target) const;
    const FieldInfo* field(std::string_view fieldName) const;
    // Class: self or an ancestor or a conformed protocol; protocol: self or a refined protocol.
    bool isKindOf(const ClassInfo* other) const;
    // Instance message visible on this class or protocol (own, inherited, protocol default).
    MessageInfo* lookup(const std::string& selector) const;
    // The class, this one or an ancestor, a send of `message` finds it in: one that declares the
    // selector on its side, or took over a protocol's default. Null for a protocol's.
    const ClassInfo* classWith(const MessageInfo* message) const;
    // A later version of a bob DLL may have another implementation for this class.
    bool mayChangeInDll(const MessageInfo* message) const;
    int slotOf(const std::string& selector) const;
    // Class-side message (own or inherited). C functions and interrupt handlers aren't inherited.
    MessageInfo* lookupClassSide(const std::string& selector) const;
    int classSlotOf(const std::string& selector) const;
    // The messages this class itself declares, on the side `message` is on.
    const std::unordered_map<std::string, MessageInfo*>& sideOf(const MessageInfo* message) const
    {
        return message->isInstance ? methods : classMethods;
    }
    // The messages without a body it neither defines nor inherits a body for, in vtable order. Any make it abstract:
    // it can't be constructed, and no object or `Class of:` value is of exactly this class.
    std::vector<const MessageInfo*> abstractMessages() const;
    bool isAbstract() const;
    // This class and every class below it.
    std::vector<const ClassInfo*> withSubclasses() const;
    // Protocol: its witness-table slots. Refined protocols' messages come first
    // (in the order they're refined), then its own in declaration order.
    std::vector<std::string> witnessSelectors() const;
    int witnessSlotOf(const std::string& selector) const;
    // Class: every protocol it conforms to, directly, by refinement or through a superclass.
    std::vector<const ClassInfo*> conformedProtocols() const;
};

// `extends T { … }` where T is a record, enum, distinct type, built-in scalar or
// string, or a class of another module (design §4.8): messages added to T, always
// called directly. A class of the same unit gets its extensions as its own messages.
struct ExtensionInfo {
    const Type* type = nullptr;
    // Made for one set of argument types (GenericCopy::isFromArguments), so extensionOf doesn't find it.
    bool isFromArguments = false;
    std::unordered_map<std::string, MessageInfo*> methods;
    std::unordered_map<std::string, MessageInfo*> classMethods;
    std::vector<MessageInfo*> messageList;
};

struct EnumMemberInfo {
    std::string name;
    // Two's-complement bits of the member's value in the storage type.
    uint64_t value = 0;
    uint32_t ordinal = 0;
    const ast::EnumMember* decl = nullptr;
    // `number: int64;`: what the member carries, or null.
    const Type* payload = nullptr;
};

struct EnumInfo {
    Origin origin;
    std::string name;
    const ast::EnumDecl* decl = nullptr;
    const Type* storage = nullptr;
    std::vector<EnumMemberInfo> members;
    Type* type = nullptr;
    // Values are 0, 1, 2 ... in declaration order, so ordinal = value.
    bool dense = true;
    // A member carries a payload: `type` is a payloadEnum, the value is the tag.
    bool hasPayloads = false;
    // Made by the analyzer for an `error` section that several types reach; never written.
    bool isErrorUnion = false;

    // `IoError`, `TargetOs` and the others no unit declares: any unit can name one, and it's the same in each.
    bool isBuiltin() const { return decl == nullptr && !isErrorUnion; }
    const EnumMemberInfo* member(std::string_view memberName) const;
    const EnumMemberInfo* memberWithValue(uint64_t value) const;
};

// `type Name := ...;`
struct NamedTypeInfo {
    Origin origin;
    std::string name;
    const ast::TypeAliasDecl* decl = nullptr;
    const Type* type = nullptr;
    bool isAlias = false;
    // `@[noalloc] type ByteHandler := { uint8 };`: the block shape, @[noalloc].
    bool noalloc = false;
    bool resolving = false;
};

struct ProgramInfo {
    std::string name;
    std::vector<MessageInfo*> messages;
    std::unordered_map<std::string, MessageInfo*> bySelector;
    MessageInfo* main = nullptr;
    Type* type = nullptr;
};

// A value computed at compile time and embedded in the program (design §8).
struct ConstEntry;

struct ConstValue {
    const Type* type = nullptr;
    // Integers, bool, enums, characters, enum sets: two's-complement bits.
    uint64_t bits = 0;
    double real = 0.0;
    std::string text;                // string
    std::vector<ConstValue> elements; // array, fixed array, set, record fields, the value of an optional
    std::vector<ConstEntry> entries; // dictionary, hashtable
    bool present = true;             // optional
};

// A dictionary's or hashtable's key and value. A struct rather than a std::pair,
// which libstdc++ won't instantiate while ConstValue is still incomplete.
struct ConstEntry {
    ConstValue key;
    ConstValue value;
};

// Something evaluated during compilation: a unit-level constant, a
// `@[compiletime] (expr)` or a `@[compiletime] { statements }` block.
struct CompileTimeItem {
    enum class Kind : uint8_t { constant, expression, block } kind = Kind::expression;
    const ast::Node* node = nullptr;
    // The code to run: an expression, or a statement group for blocks.
    const ast::Node* code = nullptr;
    // The synthesized message it's checked and compiled as (its locals, its calls).
    MessageInfo* context = nullptr;
    const Type* type = nullptr;
    const ConstValue* value = nullptr;
    bool evaluated = false;
    bool isUnused = false;   // on an unused side, so it isn't run
    // Where a unit-level block is declared (its namespace), for looking up its names.
    Origin origin;
};

// `@[constant] NAME := expr;` or `@[constant] name: T := expr;` at unit level: an
// immutable value computed at compile time.
struct ConstantInfo {
    Origin origin;
    std::string name;
    // The declaration (an Assignment or a VariableDecl), its name, its written type and value.
    const ast::Node* decl = nullptr;
    SourceRange nameRange;
    const ast::Node* typeNode = nullptr;
    const ast::Node* value = nullptr;
    CompileTimeItem* item = nullptr;
    // Without context; an untyped one (a bare literal, no written type) adapts at each use.
    const Type* type = nullptr;
    bool untyped = false;
    int state = 0; // 1 while checking (cycles), 2 when checked
};

// What fills in one parameter of a generic block.
struct GenericArgument {
    // The type, or a value's.
    const Type* type = nullptr;
    bool isValue = false;
    // A whole number, a member's ordinal, or 0 and 1. Not known while the blocks are checked on their own.
    int64_t value = 0;
    bool isKnown = true;
    // The value as written in the class's name, and the constant that stands for it in the copy.
    std::string text;
    const ConstantInfo* constant = nullptr;
};

// A class made from a generic block's (docs/bob-proposal-generics.md): `Vector of: int32`, or an `extends array of: T`
// made for `array of: int32`. Its tree
// is a copy with ids of its own, and an ordinary class to everything after name lookup.
// What the unit a generic block is written in says about its code; its copies in other units keep it.
struct GenericSettings {
    OverflowMode overflow = OverflowMode::trap;
    ReflectLevel reflect = ReflectLevel::introspect;
    bool noalloc = false;
    bool contracts = true;
};

// A generic block of the unit's `interface` section, as its interface file carries it: the source.
struct ExportedGeneric {
    std::string attributes;   // the GenericSettings that aren't the usual ones: `@[overflow: wrap]`
    std::string text;
    uint32_t column = 1;      // where `text` starts, and the line its parameters are on
    uint32_t line = 1;
};

struct GenericCopy {
    const ast::GenericDecl* block = nullptr;
    // The class, record or enum in the generic block, which is never analyzed itself, and its name there; null for a
    // copied `extends`, which has `extension` instead, the type it's for, and the message whose send first needed it.
    const ast::Node* pattern = nullptr;
    std::string patternName;
    const ast::ExtendsDecl* extension = nullptr;
    const Type* extended = nullptr;
    std::string selector;
    // What it added there, and whether arguments fill in some of its blanks: then a type can have it several times.
    const struct ExtensionInfo* added = nullptr;
    bool isFromArguments = false;
    // Why the types don't fit an `extends` block's `requires`; empty when they do.
    std::string unfit;
    // The copied tree, of what `pattern` or `extension` is.
    const ast::Node* tree = nullptr;
    // The module the block was imported from (null: this unit's own), and how far down its source a line of
    // the block is from the same line in the interface file.
    const ModuleInfo* home = nullptr;
    int64_t lineShift = 0;
    // The block is in an `interface` section, so other modules can fill it in too.
    bool isExported = false;
    GenericSettings settings;
    // Which of them it is; all null for an `extends`.
    ClassInfo* classInfo = nullptr;
    RecordInfo* record = nullptr;
    EnumInfo* enumInfo = nullptr;
    // Every unit that makes it makes the same one, and an interface may mention it.
    bool isShared = false;
    // Its place in SemanticModel::genericCopies, from 1: the SourceRange::copy of its tree.
    uint32_t number = 0;
    // The first `of:` that asked for it; the copy that is in, and how many there are up to one the unit asked for.
    const ast::Node* use = nullptr;
    const GenericCopy* neededBy = nullptr;
    int depth = 1;
    // Only while the blocks are checked on their own (analyzerRequirements.cpp): this one is filled in
    // with its block's own blanks; and copies of the block's `requires`, read with this copy's blanks.
    bool isOwn = false;
    std::vector<const ast::RequiresDecl*> requirements;
    // One for each parameter, in order.
    std::vector<GenericArgument> arguments;
    // What the parameters mean in the copy: `T`, an alias of its type; `size`, a constant whose value is known.
    std::vector<std::unique_ptr<NamedTypeInfo>> blanks;
    std::vector<std::unique_ptr<ConstantInfo>> values;
    std::vector<std::unique_ptr<CompileTimeItem>> valueItems;

    // `Vector of: int32`, and its type; null for an `extends`, and for an enum that isn't resolved yet.
    const std::string& name() const;
    const Type* type() const;
};

// The copy `type` was made as; null when it isn't a generic one filled in.
const GenericCopy* copyOf(const Type* type);

// `@[threadLocal] name: T;` at unit level: each thread has its own, made by `maker` on first use.
// Uses are in SemanticModel::selfFieldRefs, as `field`.
struct ThreadLocalInfo {
    Origin origin;
    std::string name;
    // The declaration: a VariableDecl or an Assignment.
    const ast::Node* decl = nullptr;
    SourceRange nameRange;
    MessageInfo* maker = nullptr;
    FieldInfo field;
};

// `@[executor] ui;` at unit level (docs/semantics.md "Executors"). Uses are in SemanticModel::executorRefs.
struct ExecutorInfo {
    Origin origin;
    std::string name;
    // The declaration, an ExpressionStmt.
    const ast::Node* decl = nullptr;
    SourceRange nameRange;
    std::string symbolName;
};

// An object created by `x: C;` or `x := C f: …` that lives in its creator's
// frame because it provably doesn't outlive it (design §4.3a).
struct StackObject {
    const ClassInfo* classInfo = nullptr;
    const LocalInfo* local = nullptr;
    // The `x: C;` declaration, or the constructor send.
    const ast::Node* allocation = nullptr;
    // The function whose frame holds it: a block function, or the message (block == null).
    const MessageInfo* message = nullptr;
    const BlockInfo* block = nullptr;
    bool forced = false;
};

enum class SendKind : uint8_t {
    arithmetic,
    bitwise,
    shift,
    comparison,
    logicalAnd,
    logicalOr,
    negate,
    absolute,
    squareRoot,
    boolNot,           // `b not`, which is an error (sema.oldNot)
    conversion,
    minimum,
    maximum,
    wrapArithmetic,
    step,              // `n incr`, `n decr: 2`: changes the receiver; `op` is + or -, operandType its type
    saturateArithmetic,
    coreCall,          // a message the core gives a body (`a min: b`): `core` is it, operandType what both sides are
    staticCall,
    recordConstructor,
    interval,
    blockInvoke,
    inlineIf,
    inlineToDo,
    inlineTimesRepeat,
    inlineIfNil,
    newObject,
    classStaticCall,
    classVtableCall,   // a class-side message sent to `self`, overridden below: through the class table
    directMethodCall,
    vtableCall,
    dynamicSend,
    superCall,
    fieldGet,
    fieldSet,
    referenceCompare,
    constructObject,   // `Point x: 4 y: 7`: `fields` are the public fields passed, in order

    // phase 5
    constant,          // a compile-time value: `constant` holds its bits, resultType its type
    enumValue,         // `c value`: the storage integer
    enumOrdinal,       // `c ordinal`
    enumSucc,
    enumPred,
    enumFromValue,     // `Color fromValue: n` -> Color?
    enumName,          // `c name` -> string
    enumConstruct,     // `Token number: 42`, `Token open` on a payload enum: `constant` is the member's ordinal
    enumMember,        // `Token number` naming a member, as a case label or the argument of `is:`: `constant` is the ordinal
    enumIs,            // `t is: Token number` -> bool: `constant` is the member's ordinal
    enumQuery,         // `t number` -> payload?: `constant` is the member's ordinal
    enumRange,         // the iterable of `for c in Color` / `Color red to: Color blue`
    inlineEnumDo,      // `Color do: { [c] ... }`
    distinctValue,     // `p value` on a distinct type: same bits, base type
    distinctFromValue, // `PhysAddr fromValue: n`
    opaqueValue,       // `h value` on an opaque handle: its bits as a uint64
    opaqueFromValue,   // `HWND fromValue: n` -> HWND? (nil for 0), or a cFunction from its address; unsafe
    subrangeFromValue, // `Percent fromValue: n` -> Percent?
    optionalCompare,   // `x = nil`, `x <> nil` on an optional of a plain value
    bitSetLiteral,     // `[Perm read, Perm write]` as a `set of: Perm`
    bitSetOp,          // `+ - *` on bit sets
    bitSetIncludes,
    bitSetCount,
    bitSetValue,
    bitSetFromValue,
    bitSetMutate,      // `s add: m`, `s remove: m`
    bitSetIsEmpty,

    // strings (`op` holds the selector where several share a kind)
    stringConcat,      // a + b
    stringCompare,     // = <> < <= > >= (byte-wise)
    stringView,        // s bytes / codepoints / graphemes: the same string, as a view
    stringViewCount,   // s bytes count ...
    stringByteAt,      // s bytes at: n
    stringIsEmpty,
    stringPredicate,   // startsWith: endsWith: includesSubstring:
    stringSplit,       // s split: ","  -> array of: string
    stringJoin,        // ", " join: names
    stringFromUtf8,    // string fromUtf8: bytes -> string?
    stringFromUtf8Lossy,
    stringToUtf8,      // s toUtf8 -> array of: uint8
    stringUtf16Count,  // s utf16Count -> int64: its length in UTF-16 units
    stringUtf16Into,   // s utf16Into: buffer -> int64: writes it and a NUL into a fixed array of uint16 or a slice
    stringFromC,       // string fromCString: p / fromUtf16: p [count: n]; operandType: the unit (uint8 or uint16)
    printString,       // operandType: the receiver's type
    hashValue,         // `k hash` -> uint64, on what can be a key; operandType: the receiver's type
    charValue,         // c value -> uint32
    charFromValue,     // char fromValue: n -> char?
    stringFromChar,    // c asString

    // containers
    arrayLiteral,      // resultType: the array; elements converted to its element type
    setLiteral,
    fixedArrayLiteral,
    tupleLiteral,      // `[a, b]` where a tuple is expected, `[count: a, name: b]`; resultType: the tuple
    containerCount,
    containerIsEmpty,
    containerAt,       // array/fixed array: index; dictionary/hashtable: key -> V?
    containerAtPut,
    containerAtIfAbsent,
    containerIncludes, // array/set: element; dictionary/hashtable: key (includesKey:)
    containerAdd,      // array add:, set add:
    containerRemove,   // set remove:, dictionary removeKey:
    arrayFirst,
    arrayLast,
    arrayRemoveLast,
    arraySwap,         // swap:with:, also on fixed arrays and slices
    arrayDetach,       // the core's: an array that owns its elements alone, taken out of its variable
    arrayReattach,     // the core's: puts it back into the variable, which must still be empty
    arrayElements,     // the core's: a slice of an array's or a fixed array's elements
    dictionaryKeys,
    dictionaryValues,
    inlineDo,          // do:, keysDo:, keysAndValuesDo: with a literal block (op = selector)
    collectionRange,   // the iterable of `for x in collection`

    // compile time (phase 8 of the design, phase 6 of the plan)
    constantValue,     // `value` holds it: meta results, compile-time expressions, constants
    metaInfo,          // `x meta` itself (`op` is the variable's name, if any)
    metaFields,        // `T meta fields`: an array of FieldMeta, built where it's used
    compilerDiagnostic,// `compiler error:` / `warning:` / `note:`

    // reflection (design §9)
    classOf,           // `obj class`: the receiver's class
    namedClass,        // `Button class`: classInfo
    className,         // `c name`
    classSuperclass,   // `c superclass` -> Class?
    classIsKindOf,
    classRespondsTo,
    classCompare,      // `c = d`, `c <> d` (op)
    objectIsOnStack,   // `obj isOnStack`
    objectSupports,    // `obj supports: Barker`: classInfo is the class or protocol
    classFields,       // `c fields` -> array of: FieldMeta (classInfo)
    classMessages,     // `c messages` -> array of: MessageMeta (classInfo)
    classProtocols,    // `c protocols` -> array of: string
    classGetField,     // `c get: "name" of: obj`; resultType from context
    classQualifiedName,// `c qualifiedName` -> "unit.Class"
    classSetField,     // `c set: "name" of: obj to: value`; operandType is the value's type
    classPerform,      // `c perform: "sel" on: obj with: …`; resultType from context (void without one)
    classNew,          // `c new`; resultType from context, classInfo the expected class or protocol
    classNamed,        // `Class named: "unit.Button"` -> Class?

    // pointers and slices (design §6.5); operandType is the pointer or slice type
    pointerAddress,    // `x address`: the receiver is a place; frameBound when it's a local's
    pointerLoad,       // `p contents`
    pointerStore,      // `p contents: v`
    pointerAdvance,    // `p advancedBy: n` (elements)
    pointerFromInteger,// `n asPointer` -> resultType (a pointer or optional pointer)
    pointerCast,       // `p asPointer`, `p asPointer: T`
    pointerToInteger,  // `p asUIntPtr`
    pointerSlice,      // `p slice: n`
    sliceCount,
    sliceIsEmpty,
    sliceAt,           // bounds-checked
    sliceAtPut,
    cFunctionInvoke,   // `f run: a` on a cFunction (operandType), through the C ABI
    blockContext,      // `{ … } context: [count: 0]` (D18): sets the entries' locals, answers the block

    // I/O ports and processor instructions (design §6.7); operandType is the port type
    portFromInteger,   // `n asPort` -> resultType; traps outside 0 to: 65535
    portCast,          // `p asPort`, `p asPort: T`: the same port number, another width
    portIn,            // `p contents`: one `in` of the port's width
    portOut,           // `p contents: v`: one `out`
    portAdvance,       // `p advancedBy: n`; traps outside 0 to: 65535
    portToInteger,     // `p asUInt16`
    cpuInstruction,    // `Cpu halt`, `Cpu readMsr: n` …: `op` is the selector
    interruptEntry,    // `Kernel interruptEntry: "timer"`: the handler's stub address (target) as uint64
    // Console, Clock and File messages (design §10.3): `op` is the selector,
    // `operandType` the receiver (Console/Clock meta, File meta, or a File).
    ioOperation,
    // Tasks and durations (design §10.4): `op` is the selector; `operandType` the
    // receiver (an integer for `n milliseconds`, a Duration, a block, a Task).
    taskOperation,
    // `ui run: { … }`, `ui stop` and the others of an executor.
    executorOperation,
    // @[atomic] / @[mutex] fields and Semaphore (design §10.4 decision 7): `op` names it
    // ("atomic add:", "mutex use:", "mutex waitUntil:then:", "semaphore use:", …), `field`
    // is the field (its receiver object is the send's receiver, or self for a bare name).
    lockOperation,
    // A send of a @[deferred] message (`target`): queues the receiver's work item (`field`).
    deferredSend,
    // An instance message added by an extension: a direct call of `target` with the
    // receiver (converted to `operandType`, the extended type) as self.
    extensionCall,
    // `send ifFailed { [e] … }` (design §5.6 item 4): the receiver is the failing send,
    // whose Failure entry holds the handler.
    failureHandler,
    // `check that: c [because: "…"]` in a `pre`/`post` section (design §5.6 item 3);
    // its ContractCheck says what a false condition does.
    contractCheck,
    // Vector messages (design §6.10): `op` is the selector, `operandType` the vector
    // (the receiver, or the type a class-side constructor makes).
    vectorOperation,
    // `x ifNil: default`: the unwrapped value, or the default, evaluated only when `x` is nil.
    optionalOr,
};

// One `check that:` (design §5.6 item 3): in a `pre`/`post`, or (inBody) an assertion in
// ordinary code, which traps when false.
struct ContractCheck {
    bool isPost = false;
    bool inBody = false;
    // The condition's source text (or the `because:` text), the message ("Robot move:"),
    // and where the check is, for the report and for `ContractFailure`.
    std::string text;
    std::string message;
    std::string file;
    uint32_t line = 0;
    uint32_t column = 0;
    // False when `@[contracts: off]` or `--contracts=off` removed a plain contract.
    bool enabled = true;
    // A guard: the section's `error { [e] … }` block runs instead of a trap, with `e`
    // (if written) bound to a ContractFailure.
    const ast::BlockLiteral* guard = nullptr;
    const LocalInfo* bound = nullptr;
};

// Joins `other` into what something fails with: the same type, or two classes' nearest
// common superclass (null means "can't fail"). False when they don't join.
bool joinFailure(const Type*& into, const Type* other);
// Whether failing with `type` keeps a message declared `@[fails: declared]`: the same
// type, or a subclass of a declared class.
bool failureConforms(const Type* type, const Type* declared);
// Adds what a body can fail with: classes join to their common superclass and a narrower
// number widens, as far as that goes; anything else is a type of its own.
void addSectionError(std::vector<const Type*>& types, const Type* type);
bool isErrorUnion(const Type* type);
// What a send from another module must handle: `message`'s failure joined with those of its overrides in the unit.
const Type* failureOutside(const class SemanticModel& model, const MessageInfo& message);
// The member of an error union that holds an error of `type`.
const EnumMemberInfo* errorUnionMember(const Type* errorUnion, const Type* type);

// A send that can fail, or a `fail` statement (design §5.6 item 4).
struct Failure {
    // What it fails with: the target's failure type (sends), or the value's (`fail`).
    const Type* errorType = nullptr;
    // `ifFailed { [e] … }` on the send: the block (inlined) and its parameter, if any.
    const ast::BlockLiteral* handler = nullptr;
    const LocalInfo* bound = nullptr;
    // Goes to the message's `error { }` section; otherwise (no handler) it leaves the
    // message, which then fails with it.
    bool toSection = false;
    // The send's value is thrown away (an expression statement), so the handler is
    // statements that may carry on, and the send answers a zero value.
    bool discardsValue = false;
};

// A step of an error-return trace, written into the program as a constant.
struct TraceSite {
    int32_t kind = 0;  // abi::TraceKind
    std::string file;
    int32_t line = 0;
    int32_t column = 0;
    std::string message;
};

// How a send node is implemented. `operandType` is the type every operand is
// converted to before the operation; `op` is the operator ("+", "<") for
// arithmetic-like kinds.
struct SendInfo {
    SendKind kind = SendKind::staticCall;
    std::string op;
    const Type* operandType = nullptr;
    const Type* resultType = nullptr;
    OverflowMode overflow = OverflowMode::trap;
    const MessageInfo* target = nullptr;
    // What src/core/scalar.bob declares for this send of a scalar type's message; `target` is null then.
    const MessageInfo* core = nullptr;
    const RecordInfo* record = nullptr;
    const ClassInfo* classInfo = nullptr;
    const FieldInfo* field = nullptr;
    // executorOperation: the executor it's sent to.
    const struct ExecutorInfo* executor = nullptr;
    int slot = -1;
    // constant: the value's bits. enum sends: the enum.
    uint64_t constant = 0;
    const EnumInfo* enumInfo = nullptr;
    std::vector<const FieldInfo*> fields;
    const ConstValue* value = nullptr;
    // `perform:`: the type each `with:` argument is passed as.
    std::vector<const Type*> argumentTypes;
    // blockInvoke / cFunctionInvoke: what the block receives, one node per parameter
    // (`b run: [x, y]` gives x and y; no list is built).
    std::vector<ast::Node*> arguments;
    // `x address` of a local (or a field of one): the pointer must not outlive the frame.
    bool frameBound = false;
    // A send or field read from outside a @[shareable] object: it takes the object's turn
    // (an @[async] target is queued on the object instead).
    bool takesTurn = false;
    // constructObject, namedClass: of the class a message was sent to, which may be a
    // subclass of `classInfo`.
    bool ofReceivingClass = false;
    // The message has no result (`resultType` is void) and the send's value is used: it
    // answers the instance it operates on (D16), of this type.
    const Type* answers = nullptr;
};

// The node a send is sent to; null when `send` isn't one.
const ast::Node* sendReceiver(const ast::Node* send);
// Whether sending can run `message`: the target, or for a table call an override of it.
bool mayRun(const SendInfo& send, const MessageInfo* message);
// It may run an override in a module this one can't see (`@[open]`).
bool mayRunUnseen(const SendInfo& send);
// Every message the send may run; none when that can't be known here.
std::vector<const MessageInfo*> implementationsOf(const class SemanticModel& model, const SendInfo& send);
// Whether the send changes the variable or field it's sent to: a @[mutating] message, or a built-in like `add:`.
bool changesReceiver(const SendInfo& send);

// `_ := value;`: the value is worked out and let go.
bool isDiscard(const ast::Assignment* assignment);
// Why running it may allocate, or empty.
std::string allocationReasonOf(const MessageInfo& message);

// Whether code of `code` can use what `declaring` keeps private: on any object if it's the same class, on `self` in a subclass.
bool canUsePrivate(const ClassInfo* code, const ClassInfo* declaring, bool onSelf);
// The same for sending `target`, a private message found in the class of the receiver.
bool canSendPrivate(const ClassInfo* code, const MessageInfo* target, const ClassInfo* receiver, bool onSelf);

// One case label as an inclusive range of the subject's values, stored as
// two's-complement bit patterns and compared with the subject's signedness.
struct CaseRange {
    uint64_t low = 0;
    uint64_t high = 0;
    // An entry that names a class or protocol the object is tested against (docs/semantics.md "`case` over
    // classes"); null when every object that gets there is one.
    const ClassInfo* classInfo = nullptr;
};

// `for x in obj` over a class's `do:` (design §5.5, D19): run as `obj do: { [x] body }`,
// where the block answers true to carry on. Hidden locals of the enclosing function: the
// subject, the loop's state (0 running, 1 broke, 2 returning, 3 ended) and, for a
// `return x` in the body, x until the loop has ended.
struct ForDoInfo {
    const ast::ForStmt* loop = nullptr;
    const ast::KeywordSend* send = nullptr;
    const ast::BlockLiteral* body = nullptr;
    const BlockInfo* block = nullptr;
    LocalInfo* subject = nullptr;
    LocalInfo* state = nullptr;
    LocalInfo* result = nullptr;
    // The loop variable's written type (`for n: Node in tree`), or null.
    const Type* declared = nullptr;
    // A `return` in the body (directly, or in a for-do loop inside it) leaves through this loop.
    bool returns = false;
};

// `{ … } context: [count: 0]` (design §5.5, D18): each entry is a hidden local of the
// enclosing function, set from its initializer where the block is made and seen inside the
// block under the entry's name. The block captures it like any other variable.
struct BlockContextInfo {
    const ast::KeywordSend* send = nullptr;
    std::vector<std::string> names;
    std::vector<LocalInfo*> locals;
    std::vector<const ast::Node*> initializers;
};

// All results are keyed by AST node id so tools can query them for any node.
// An imported module or lib, read from its interface file.
struct ModuleInfo {
    std::string name;
    std::string version;
    std::string fingerprint;
    // Its interface says it acts through reflection (`@[reflector: "needed"]`).
    bool needsReflector = false;
    // The import libraries it needs (`@[links: "user32 gdi32"]` in its interface).
    std::vector<std::string> links;
    // Built as a bob DLL (`dll: "name.dll"` in its interface): its code is in that DLL,
    // which shares bobrt.dll, so an importer does too (design §6.9).
    std::string dll;
    std::string interfacePath;
    // The module's source file: the interface's `source:`, or where an in-memory interface came from; may be empty.
    std::string sourcePath;
    // The compiled code next to the interface (`.lib`, else `.obj`); empty if missing.
    std::string libraryPath;
    // The modules this one was compiled against, with their interfaces' fingerprints.
    std::vector<std::pair<std::string, std::string>> dependencies;
    ProgramInfo program;
    Type* type = nullptr;
    std::string text;
    std::shared_ptr<const parser::ParsedUnit> parsed;   // may be an InterfaceCache's
    // `text` under the module's source path: what a place in one of its generic blocks is found in.
    std::unique_ptr<SourceFile> file;
    // The line of each of its generic blocks in the source (`lines:` in its interface).
    std::vector<uint32_t> genericLines;
};

// The scalar types' messages, as src/core/scalar.bob declares them. Not one of the imported `modules`:
// nothing names it, and no interface depends on it.
struct CoreInfo {
    ModuleInfo module;
    const ast::Unit* unit = nullptr;
    std::unordered_map<const Type*, ExtensionInfo> types;
    std::vector<std::unique_ptr<MessageInfo>> owned;
    std::vector<std::unique_ptr<LocalInfo>> locals;
    // src/core/containers.bob: generic blocks, filled in as an imported module's are, and what they offer each kind of type.
    ModuleInfo containers;
    const ast::Unit* containersUnit = nullptr;
    std::vector<std::pair<TypeKind, const ast::MessageDecl*>> offered;
};

// The built-in number behind a distinct type or a subrange; any other type itself.
const Type* baseNumber(const Type* type);

// What `message`, one the core declares for the type behind `type`, answers a `type`. Null when a `type` doesn't understand it.
const Type* coreResult(const Type* type, const MessageInfo* message);

// A selector as part of a symbol's name.
std::string selectorSymbol(const std::string& selector);

class SemanticModel {
public:
    TypeTable types;
    ProgramInfo program;
    std::unique_ptr<CoreInfo> core;
    // `--profile=freestanding|uefi` (design §6.4).
    bool freestanding = false;
    // The built-in `File` class (one private `handle: int64`, 0 = not open) and the
    // enums `IoError` and `FileMode` (design §10.3), created on first use unless the
    // unit declares those names itself.
    ClassInfo* fileClass = nullptr;
    // The built-in `Library` (design §6.9): a loaded bob DLL, one private `handle: int64`
    // (its image). A unit whose code uses it loads DLLs at run time, so it shares the runtime.
    ClassInfo* libraryClass = nullptr;
    bool loadsLibraries = false;
    EnumInfo* ioErrorEnum = nullptr;
    EnumInfo* fileModeEnum = nullptr;
    // `ThreadOptions` and the enums of its fields, `ThreadPriority` and `ComApartment`
    // (docs/semantics.md "Thread options"), created together on first use.
    ClassInfo* threadOptionsClass = nullptr;
    EnumInfo* threadPriorityEnum = nullptr;
    EnumInfo* comApartmentEnum = nullptr;
    // What `Target` answers (docs/semantics.md "Target"), each created on first use.
    EnumInfo* targetOsEnum = nullptr;
    EnumInfo* targetArchitectureEnum = nullptr;
    EnumInfo* targetProfileEnum = nullptr;
    // `NativeThread`, what `duplicateNativeHandle` answers: one private `handle: uint64`,
    // closed with the object. Nothing changes it, so tasks can share one.
    ClassInfo* nativeThreadClass = nullptr;
    // `extends Platform { … }`: the freestanding runtime's hooks (no `main`, not sendable).
    ProgramInfo platform;
    std::vector<std::unique_ptr<RecordInfo>> records;
    std::vector<std::unique_ptr<MessageInfo>> messages;
    std::vector<std::unique_ptr<LocalInfo>> locals;
    std::vector<std::unique_ptr<BlockInfo>> blockInfos;
    // Node ids: the unit's from 1; the imported interfaces' from 2^24, one after another
    // (Analyzer::loadModule); the nodes the analyzer makes (a for-do loop's send and block)
    // from 2^30; the copies of generic classes from 2^31.
    static constexpr ast::NodeId kFirstModuleId = 0x01000000;
    ast::AstArena syntheticNodes{0x40000000};
    ast::AstArena copiedNodes{0x80000000};
    std::vector<std::unique_ptr<GenericCopy>> genericCopies;
    std::vector<ExportedGeneric> exportedGenerics;
    // For tools (AnalyzeOptions::forTools): the analysis in which each generic block of the unit is filled in with its
    // own blanks (Analyzer::checkBlocks), which says what the names in a block mean; its copies with `isOwn` are those.
    // Null when nothing in the unit is generic. The other two are only in there.
    std::shared_ptr<SemanticModel> blockModel;
    struct RequiredOfBlank {
        const ast::MessageDecl* decl = nullptr;
        const Type* result = nullptr;
    };
    std::unordered_map<const Type*, std::vector<RequiredOfBlank>> blankMessages;   // by the blank
    std::unordered_map<ast::NodeId, const ast::MessageDecl*> requiredSends;        // sends to a value of a blank
    std::vector<std::unique_ptr<ClassInfo>> blankClasses;                          // not in `classes`: no program has them
    // For tools too: the messages generic blocks have for a type, sent or not, by the types the unit's code has.
    std::unordered_map<const Type*, std::vector<const ast::MessageDecl*>> genericOffers;
    std::vector<std::unique_ptr<ForDoInfo>> forDoInfos;
    std::unordered_map<ast::NodeId, ForDoInfo*> forDoLoops;
    std::unordered_map<const BlockInfo*, ForDoInfo*> forDoBlocks;
    // Keyed by the `context:` send's id.
    std::unordered_map<ast::NodeId, BlockContextInfo> blockContexts;
    std::vector<std::unique_ptr<ClassInfo>> classes;
    std::vector<std::unique_ptr<EnumInfo>> enums;
    std::vector<std::unique_ptr<EnumInfo>> errorUnions;
    std::vector<std::unique_ptr<NamedTypeInfo>> namedTypes;
    // In declaration order (imported modules' first), so interfaces are written stably.
    std::vector<std::unique_ptr<ExtensionInfo>> extensions;

    NodeMap<const Type*> expressionTypes;
    // What each written type (and each part of one) stands for; the error type when it didn't resolve.
    NodeMap<const Type*> typeNodes;
    // The unit's own written names of types and constants (a TypeName, an Identifier, a qualified FieldAccess): the
    // declaration each resolved to, an alias's own and not what it stands for. It may be in an imported interface.
    NodeMap<const ast::Node*> nameDeclarations;
    // A class's name (or a class-side `self`) used as a value, a `Class of: C`: the class it names.
    std::unordered_map<ast::NodeId, const ClassInfo*> classValues;
    // The same for a `use x { A, B }` line's names, in order; null for one that isn't there.
    std::unordered_map<ast::NodeId, std::vector<const ast::Node*>> useDeclarations;
    NodeMap<const BlockInfo*> blocks;
    NodeMap<const LocalInfo*> localRefs;
    // Reads of an optional local that the flow proves holds a value (docs/semantics.md
    // "Optionals"): typed as the value, unwrapped by codegen.
    std::unordered_set<ast::NodeId> narrowedReads;
    // Reads of a local that `supports:` narrowed: every type its object is known to have there. The read's own
    // type is the one its use needs, else the first.
    std::unordered_map<ast::NodeId, std::vector<const Type*>> supportedReads;
    NodeMap<SendInfo> sends;
    NodeMap<const FieldInfo*> fieldRefs;
    // Bare identifiers inside instance messages that name a field of self.
    NodeMap<const FieldInfo*> selfFieldRefs;
    std::unordered_map<ast::NodeId, std::vector<CaseRange>> caseRanges;
    std::unordered_set<ast::NodeId> implicitDeclarations;
    // `case` statements that cover every value of their subject (no `else` needed).
    std::unordered_set<ast::NodeId> exhaustiveCases;
    // Conditions decided when compiling (analyzerDecided.cpp): those of an `if`, and the left sides of `and` and `or`.
    struct DecidedCondition {
        bool value = false;
        bool isConstant = true;   // false: part of it still has to run
    };
    std::unordered_map<ast::NodeId, DecidedCondition> decidedConditions;
    const DecidedCondition* decidedCondition(const ast::Node* condition) const;
    // The entry a decided `case` always takes; null for its `else`.
    std::unordered_map<ast::NodeId, const ast::CaseEntry*> decidedCases;
    // The sides that never run, so have no code, and why.
    struct UnusedSide {
        const ast::Node* side = nullptr;
        std::string why;
    };
    std::unordered_map<ast::NodeId, UnusedSide> unusedSides;
    // A `case` whose arms name types over an error with only one possible type: its
    // entries' ranges are 0, and nothing is tested.
    std::unordered_set<ast::NodeId> singleErrorCases;
    // `x: C;` declarations of class type: construct a C with every field defaulted.
    std::unordered_map<ast::NodeId, const ClassInfo*> defaultObjects;
    // Allocation statements whose object goes on the stack, keyed by the statement.
    std::unordered_map<ast::NodeId, StackObject> stackObjects;
    // Each variable scope (LocalInfo::scope) to the scope around it; the message's own is null.
    std::unordered_map<const void*, const void*> scopeParents;
    // `scope` is `outer` or nested inside it.
    bool scopeWithin(const void* scope, const void* outer) const;
    std::vector<std::unique_ptr<ConstantInfo>> constants;
    std::vector<std::unique_ptr<ThreadLocalInfo>> threadLocals;
    std::vector<std::unique_ptr<ExecutorInfo>> executors;
    // Names of executors used as receivers.
    std::unordered_map<ast::NodeId, const ExecutorInfo*> executorRefs;
    // Blocks that count on running inside a `run:` around them, which may have ended when they're run: they check
    // as they start. Each executor with what needs it, for the trap's text.
    std::unordered_map<const BlockInfo*, std::vector<std::pair<const ExecutorInfo*, std::string>>> blockExecutors;
    // Stands in for the object their `field`s belong to; not among `classes`.
    std::unique_ptr<ClassInfo> threadLocalOwner;
    // Imported modules, in load order (dependencies first).
    std::vector<std::unique_ptr<ModuleInfo>> modules;
    std::map<std::string, ModuleInfo*, std::less<>> modulesByName;
    std::vector<std::unique_ptr<CompileTimeItem>> compileTimeItems;
    std::vector<std::unique_ptr<ConstValue>> constValues;
    // Identifiers that name a unit-level constant.
    std::unordered_map<ast::NodeId, ConstantInfo*> constantRefs;
    // `@[compiletime] (expr)` and `@[compiletime] { }` nodes.
    std::unordered_map<ast::NodeId, CompileTimeItem*> compileTimeNodes;
    // The classes `meta fields` / `c fields` and `c messages` return instances of, created on first use.
    ClassInfo* fieldMetaClass = nullptr;
    ClassInfo* messageMetaClass = nullptr;
    // `CpuidResult { eax; ebx; ecx; edx }`, what `Cpu cpuid:` returns; kept out of `records`
    // so it never appears in an interface.
    std::unique_ptr<RecordInfo> cpuidRecord;
    // `InterruptFrame { rip; cs; rflags; rsp; ss }` (uint64 each), what the CPU pushes; kept out like cpuidRecord.
    std::unique_ptr<RecordInfo> interruptFrameRecord;
    // The work item of a @[deferred] message (BobDeferredWork, four words), kept out likewise.
    std::unique_ptr<RecordInfo> deferredWorkRecord;
    // The unit, or a module it imports, acts through reflection (`perform:`,
    // `set:of:to:`, `new`, `Class named:`), so its program's main needs a Reflector.
    bool needsReflector = false;
    // The unit's own `@[links: "user32 gdi32"]` (and, for a module, the `.def` files it was
    // built with): import libraries its code needs. Interfaces write them back.
    std::vector<std::string> links;
    // Set by the driver for `bobc --dll=bob`: the DLL the unit's interface names.
    std::string dllName;
    // Set by the driver: the options the unit was built with (driver::moduleStamp), which its
    // interface records as `built:` (outside the fingerprint) so `bobc --make` can tell.
    std::string buildStamp;
    // The imported modules whose code the unit's compile-time code ran, with every module those were
    // compiled against: a change to one's code, not only to its interface, can change this unit's
    // (`runs:` in an interface, outside the fingerprint). Set by compiletime::evaluate.
    std::set<std::string> modulesRun;
    // Locals that only ever hold stack objects (or nil): no retain/release on them.
    std::unordered_set<const LocalInfo*> stackOnlyLocals;
    // Block functions whose environment lives in the creating frame, because the
    // block provably doesn't outlive it. Every other block is a heap closure.
    std::unordered_set<const BlockInfo*> stackBlocks;
    // Why a block analysed in a message body became a heap closure (for tools).
    std::unordered_map<const BlockInfo*, std::string> blockEscapes;
    // Mutable variables captured by a heap closure: they live in a heap box that
    // the frame and the closures share, so every one sees the same variable.
    std::unordered_set<const LocalInfo*> boxedLocals;
    // Variables a block on the stack reads in place (by address): they live until the
    // function returns rather than to the end of their scope (docs/semantics.md "Scope exit").
    std::unordered_set<const LocalInfo*> stackCapturedLocals;
    // Functions the effect analysis proved never allocate, whatever they're given (proposals
    // §1.3 R2): nothing in them or what they call can drop a reference, so their reference
    // reads are borrowed (+0) and the generator emits no retain or release in them.
    std::unordered_set<const MessageInfo*> borrowedMessages;
    std::unordered_set<const BlockInfo*> borrowedBlocks;
    // Reads of a variable that a later part of the same expression changes (`f: s with: s clear`):
    // each keeps its value alive until the statement ends.
    std::unordered_set<ast::NodeId> heldReads;
    // Accessor sends whose answer a send changes (`p` in `p position moveBy: 3` is evaluated once):
    // the synthetic setter send that stores it, or null when the field is changed in place.
    std::unordered_map<ast::NodeId, const ast::KeywordSend*> writeBacks;
    const ast::KeywordSend* writeBackOf(const ast::Node* accessor) const;
    // The variable, field or element that changing `place` changes: past the accessors of values
    // (`r width double` changes `r`).
    const ast::Node* changedPlace(const ast::Node* place) const;
    // Capture-free block literals that become plain C functions (design §6.6).
    std::unordered_set<const BlockInfo*> cFunctionBlocks;
    // Blocks sent `start` (design §10.4): heap closures that copy what they
    // capture, so the task never shares a variable with the code that started it.
    std::unordered_set<const BlockInfo*> startedBlocks;
    // Sends that can fail and `fail` statements, keyed by the node (design §5.6 item 4).
    std::unordered_map<ast::NodeId, Failure> failures;
    // `check that:` sends (design §5.6 item 3).
    std::unordered_map<ast::NodeId, ContractCheck> contractChecks;
    // `ContractFailure { part: ContractPart; text: string; line: int32; column: int32 }`, made
    // on first use and kept out of `records` (and so out of interfaces), like interruptFrameRecord.
    std::unique_ptr<RecordInfo> contractFailureRecord;
    EnumInfo* contractPartEnum = nullptr;
    // Error-return traces (design §5.6 item 4): whether this unit records them
    // (--error-traces), where each `fail` and caught failing send is, and the built-in
    // `TraceStep { kind: TraceKind; line, column: int32; file, message: string }` that
    // `Console trace` answers an array of (made on first use, like ContractFailure).
    bool errorTraces = false;
    std::unordered_map<ast::NodeId, TraceSite> traceSites;
    std::unique_ptr<RecordInfo> traceStepRecord;
    EnumInfo* traceKindEnum = nullptr;

    const Failure* failureOf(const ast::Node* node) const;
    const Type* typeOf(const ast::Node* node) const;
    const LocalInfo* localOf(const ast::Node* node) const;
    const SendInfo* sendOf(const ast::Node* node) const;
    const FieldInfo* fieldOf(const ast::Node* node) const;
    const BlockInfo* blockOf(const ast::Node* node) const;
    const RecordInfo* recordNamed(std::string_view name) const;
    ClassInfo* classNamed(std::string_view name) const;
    ConstantInfo* constantNamed(std::string_view name) const;
    // How long this analysis spent on the core before the unit's own declarations (`bobc --time-phases`).
    int64_t coreNanoseconds = 0;
    ModuleInfo* moduleNamed(std::string_view name) const;
    EnumInfo* enumNamed(std::string_view name) const;
    const NamedTypeInfo* namedType(std::string_view name) const;
    // The extension of exactly this (canonical) type, or null.
    const ExtensionInfo* extensionOf(const Type* type) const;
    // What the core declares for a value of `type`, or with `classSide` for its name, or null.
    const MessageInfo* coreMessage(const Type* type, const std::string& selector, bool classSide = false) const;
    // Every message of the core that a value of `type` understands, or with `classSide` its name, in the core's order.
    std::vector<const MessageInfo*> coreMessagesOf(const Type* type, bool classSide) const;
    // The same of the core's generic blocks, which have no MessageInfo until one is sent.
    std::vector<const ast::MessageDecl*> coreGenericMessagesOf(const Type* type, bool classSide) const;
    // Whether it was filled in from one of the core's generic blocks.
    bool isFromCore(const Origin& origin) const;
};

// How a block literal is compiled (design §5.5 `meta representation`), once escape analysis has run.
enum class BlockRepresentation : uint8_t { inlined, function, stackFunction, heapClosure, cFunction };
BlockRepresentation blockRepresentation(const SemanticModel& model, const BlockInfo* block);
const char* blockRepresentationName(BlockRepresentation representation);
// The block outlives the frame that made it; `reason` says why.
bool blockEscapes(const SemanticModel& model, const BlockInfo* block, std::string* reason = nullptr);
// How a block holds a variable it captures: in place (a stack block), in a shared box, or a copy.
enum class CaptureHolding : uint8_t { reference, box, copy };
CaptureHolding captureHolding(const SemanticModel& model, const BlockInfo* block, const LocalInfo* local);
const char* captureHoldingName(CaptureHolding holding);
// A type as bob source, `grouped` in brackets where a type message needs them: `[Vector of: n.Date]`. Types
// of other modules and of namespaces are written with where they're from.
std::string qualifiedTypeName(const Type* type, const SemanticModel& model, bool grouped);
// The names of the units whose declarations fill in a generic class, in order.
std::set<std::string> modulesIn(const Type* type, const SemanticModel& model);
// Where `range` is in a source file: `unit`, the compiled one's (may be null), or for the code of another
// module's generic block, that module's.
struct SourcePlace {
    const SourceFile* file = nullptr;
    LineColumn at;
    // The text at `range`; in an interface file's copy of the block, the same as in the source.
    std::string_view text;
};
SourcePlace placeOf(const SemanticModel& model, const SourceFile* unit, SourceRange range);
// The same text for two types only when they are the same type: a module and a namespace of the unit may
// share a name, and two written tuples of blocks have a `Type` each.
std::string typeIdentity(const Type* type, const SemanticModel& model);
// The name a captured variable is written with: a context entry's hidden local gives the entry's name.
std::string capturedName(const LocalInfo* local);

}
