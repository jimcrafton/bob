#pragma once

#include <cstdint>
#include <map>
#include <tuple>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bob::sema {

struct RecordInfo;
struct FieldInfo;
struct ProgramInfo;
struct ClassInfo;
struct EnumInfo;
struct EnumMemberInfo;

enum class TypeKind : uint8_t {
    error,
    voidType,
    boolType,
    integer,
    real,
    record,
    meta,
    placeholder,
    block,
    blockToInfer,
    classType,
    optional,
    nilType,
    enumType,
    subrange,
    string,
    character,
    array,
    dictionary,
    hashtable,
    set,
    fixedArray,
    // The result of `x meta`: compile-time information about `inner` (a type).
    metaInfo,
    // The `compiler` object, reachable only from compile-time code.
    compilerObject,
    // `s bytes`, `s codepoints`, `s graphemes`: the string itself, seen as a collection.
    // `count` is the view (0 bytes, 1 codepoints, 2 graphemes), `inner` the element type.
    stringView,
    // `Class`: a class's static descriptor (design §9), a plain pointer value. `Class of: C`
    // is C or a class below it: C is `inner`, and `key` is the plain `Class` it widens to.
    classObject,
    // `Reflector`: the build-time switch for invoke-level reflection; only `main`'s parameter.
    reflector,
    // `pointer to: T` / `volatilePointer to: T` (design §6.5): one T, never null; `inner` is T.
    pointer,
    // `slice of: T`: a pointer and a count, bounds-checked; `inner` is T.
    slice,
    // `cFunction { T… [R] }` (design §6.6): a plain C function pointer, never null;
    // `params` and `result` as for a block.
    cFunction,
    // `port of: T` (design §6.7): an x86 I/O port number (uint16) whose accesses
    // are `in`/`out` of T's width; `inner` is T (uint8, uint16 or uint32).
    ioPort,
    // `Cpu`: the receiver of the processor's own instructions (design §6.7).
    cpu,
    // `Target`: what the program is built for (docs/semantics.md "Target").
    target,
    // `Console` and `Clock`: receivers of built-in class-side messages (design §10.3).
    console,
    clock,
    // `Thread`: the receiver of `Thread current` (docs/semantics.md "Threads").
    thread,
    // The receiver that the name of an `@[executor]` is.
    executor,
    // `Task of: T` (design §10.4): a block running on another thread; `inner` is T
    // (void for a task with no result). Reference counted, like an object.
    task,
    // `Tasks`: the receiver of `Tasks run:`, and the type of its block's group
    // parameter, which exists only inside that block (not a value).
    taskGroup,
    // `TaskPool` (design §10.4 decision 9): workers that tasks can be started on.
    // Reference counted, like an object, and shareable.
    taskPool,
    // `Semaphore` (design §10.4 decision 7): a count of uses, shared like a TaskPool.
    semaphore,
    // `Interrupts`: the receiver of `Interrupts runDeferred` (design §6.8 decision 8).
    interrupts,
    // `type HWND := opaque;` (design §6.9 step 1): a word from C that bob only passes
    // back, never null (`HWND?` is the nullable one), not reference counted; each
    // declaration is its own type.
    opaque,
    // `real64x2`, `real64x4`, `real32x4`, `real32x8` (design §6.10): `count` lanes of the
    // real `inner`, operated on element-wise; `bits` is the whole width.
    vector,
    // An enum with at least one payload member (`enum Token { number: int64; open; }`):
    // a tag (`bits` wide) and the largest payload, not an ordinal type. `enumInfo` as for enums.
    payloadEnum,
    // `T` while a generic block is checked on its own (analyzerRequirements.cpp): a type that
    // understands only what the block requires. `count` tells blanks apart. Never leaves that check.
    blank,
};

// `meta` is the class side of something named in an expression: the program
// (`hello fact: 5`, `self` in a static message) or a type (`Point x: 1 y: 2`,
// `Color red`).
// `placeholder` is a built-in type name that exists but isn't implemented yet
// (slice, pointer, ...): it can be named, but values of it can't be used.
// `block` is a block type; `blockToInfer` is the bare type name `block`, whose
// parameter and result types are inferred from how it's used.
struct Type {
    TypeKind kind = TypeKind::error;
    std::string name;
    // integer, real; enums and subranges carry their storage integer here too.
    uint32_t bits = 0;
    bool isSigned = false;
    // pointer: every access through it is volatile (`volatilePointer to: T`).
    bool isVolatile = false;
    RecordInfo* record = nullptr;
    const Type* instance = nullptr;
    ProgramInfo* program = nullptr;

    // block: parameter types and result (void = no result). While a bare `block`
    // parameter is being inferred, `pending` is set and entries may be null.
    std::vector<const Type*> params;
    const Type* result = nullptr;
    bool pending = false;
    bool arityKnown = false;
    // block: the parameters' labels (`{ width: int32, height: int32 -> int32 }`, D18), or empty.
    std::vector<std::string> labels;
    // block: `@[noalloc] { … }` (proposals §1.9): running it never allocates. Converts to
    // the plain shape, never the reverse.
    bool noalloc = false;

    // classType: the class or protocol (instances are references); meta of a
    // class uses `instance`.
    ClassInfo* classInfo = nullptr;
    // `Self`, the result of a class-side message: the class it was sent to, seen from inside. An
    // object of `classInfo` or a class below it, so `resolved` is that class's type.
    bool isSelf = false;
    // optional: the wrapped type. subrange: the base (an integer or enum type).
    // array, set, fixedArray: the element type. dictionary, hashtable: the value type.
    const Type* inner = nullptr;
    // hashtable: the key type. fixedArray: the index type (enum or subrange). task: the failure type, or null.
    const Type* key = nullptr;
    // fixedArray: number of elements.
    uint64_t count = 0;

    // enumType
    EnumInfo* enumInfo = nullptr;
    // subrange bounds: integer values for integer subranges, ordinals for enum ones.
    int64_t low = 0;
    int64_t high = 0;
    // A distinct named type (`type PhysAddr := uint64;`): the type it was made from.
    // It has the same kind and storage, but its own identity.
    const Type* distinctOf = nullptr;

    // blank: `requires` lists `=` and `hash`, so whatever fills it in can be a key.
    bool isKey = false;

    // Containers whose element type is inferred from first use (`b: array;`)
    // start pending; once known, `resolved` points to the canonical type.
    const Type* resolved = nullptr;
};

// One element of a tuple type: its label ("" when unnamed) and type.
struct TupleElement {
    std::string label;
    const Type* type = nullptr;
};

class TypeTable {
public:
    TypeTable();
    ~TypeTable();

    const Type* error() const { return error_; }
    const Type* voidType() const { return void_; }
    const Type* boolType() const { return bool_; }
    const Type* integer(uint32_t bits, bool isSigned) const;
    const Type* real(uint32_t bits) const;
    const Type* int32() const { return integer(32, true); }
    const Type* int64() const { return integer(64, true); }
    const Type* uint8() const { return integer(8, false); }
    const Type* real64() const { return real(64); }
    const Type* string() const { return string_; }
    const Type* character() const { return character_; }
    // The built-in vector of `lanes` reals of `bits` each, or nullptr if there isn't one.
    const Type* vector(uint32_t bits, uint64_t lanes) const;

    // Primitive and placeholder names (`int32`, `byte`, `string`, ...); nullptr if not built in.
    const Type* builtin(std::string_view name) const;

    Type* addRecord(RecordInfo* record);
    // `[int32, string]`, `[count: int32, name: string]`: one type per element list (labels
    // included), a record with `isTuple`. Labels are all empty or all set.
    const Type* tupleOf(const std::vector<TupleElement>& elements);
    // The same elements without labels.
    const Type* unlabelled(const Type* tuple);
    const Type* metaOf(const Type* instance);
    const Type* addBlank(const std::string& name, uint64_t number, bool isKey);
    Type* addProgram(ProgramInfo* program);

    Type* addClass(ClassInfo* info);
    const Type* selfOf(const Type* classType);
    const Type* optionalOf(const Type* inner);
    const Type* nilType() const { return nil_; }

    Type* addEnum(EnumInfo* info, const Type* storage);
    Type* addPayloadEnum(EnumInfo* info, const Type* tagStorage);
    // A named subrange (`type Percent := 0 to: 100;`) is its own type; an inline one (`inlineForm`) is shared.
    const Type* subrange(const Type* base, int64_t low, int64_t high, const std::string& name, bool inlineForm = false);
    const Type* distinct(const Type* base, const std::string& name);
    // `base`: the handle it converts to implicitly (`opaque inherits HGDIOBJ`), or nullptr.
    const Type* opaque(const std::string& name, const Type* base = nullptr);

    const Type* arrayOf(const Type* element);
    const Type* dictionaryOf(const Type* value);
    const Type* hashtableOf(const Type* key, const Type* value);
    const Type* setOf(const Type* element);
    const Type* fixedArrayOf(const Type* element, const Type* index, uint64_t count);
    const Type* stringView(int view);
    // The type of `x meta` for a subject type, and of the `compiler` object.
    const Type* metaInfoOf(const Type* subject);
    const Type* compilerObject() const { return compiler_; }
    const Type* classObject() const { return classObject_; }
    // `Class of: C`.
    const Type* classOf(const Type* classType) const;
    const Type* reflector() const { return reflector_; }
    // The one block type that stands for a block's shape (params and result); other types unchanged.
    const Type* blockShape(const Type* type);
    const Type* pointerTo(const Type* pointee, bool isVolatile);
    const Type* sliceOf(const Type* element);
    const Type* portOf(const Type* data);
    const Type* cpu() const { return cpu_; }
    // Not a `builtin`: a unit may declare a type with this name.
    const Type* target() const { return target_; }
    const Type* interrupts() const { return interrupts_; }
    const Type* console() const { return console_; }
    const Type* clock() const { return clock_; }
    const Type* thread() const { return thread_; }
    const Type* executor() const { return executor_; }
    // `ThreadId`: a distinct uint64 numbering threads.
    const Type* threadId() const { return threadId_; }
    const Type* taskGroup() const { return taskGroup_; }
    const Type* taskPool() const { return taskPool_; }
    const Type* semaphore() const { return semaphore_; }
    // `Duration`: a distinct int64 of nanoseconds (design §10.4).
    const Type* duration() const { return duration_; }
    // A failing task (`Task of: R fails: E`) keeps E in `key`.
    const Type* taskOf(const Type* result, const Type* failure = nullptr);
    const Type* cFunction(std::vector<const Type*> params, const Type* result);
    // A container whose element (and key) types are still to be inferred.
    Type* pendingContainer(TypeKind kind);

    const Type* block(std::vector<const Type*> params, const Type* result, bool noalloc = false, std::vector<std::string> labels = {});
    // The same shape with these labels (none: unlabelled).
    const Type* labelledBlock(const Type* block, const std::vector<std::string>& labels);
    // The same shape, `@[noalloc]`.
    const Type* noallocBlock(const Type* block);
    // A fresh, mutable block type whose shape is filled in by inference.
    Type* pendingBlock();

private:
    Type* own(Type type);

    std::vector<std::unique_ptr<Type>> owned_;
    std::unordered_map<std::string, const Type*> builtins_;
    std::unordered_map<const Type*, const Type*> metas_;
    std::unordered_map<const Type*, const Type*> optionals_;
    std::unordered_map<const Type*, const Type*> selves_;
    std::map<std::pair<int, std::pair<const Type*, const Type*>>, const Type*> containers_;
    // Subranges written inline, by base and bounds: `[0 to: 3]` is one type wherever it's written.
    std::map<std::tuple<const Type*, int64_t, int64_t>, const Type*> inlineSubranges_;
    const Type* nil_ = nullptr;
    const Type* error_ = nullptr;
    const Type* void_ = nullptr;
    const Type* bool_ = nullptr;
    const Type* string_ = nullptr;
    const Type* character_ = nullptr;
    const Type* views_[3] = {};
    const Type* compiler_ = nullptr;
    const Type* classObject_ = nullptr;
    const Type* reflector_ = nullptr;
    const Type* cpu_ = nullptr;
    const Type* target_ = nullptr;
    const Type* interrupts_ = nullptr;
    const Type* console_ = nullptr;
    const Type* clock_ = nullptr;
    const Type* thread_ = nullptr;
    const Type* executor_ = nullptr;
    const Type* threadId_ = nullptr;
    const Type* taskGroup_ = nullptr;
    const Type* taskPool_ = nullptr;
    const Type* semaphore_ = nullptr;
    const Type* duration_ = nullptr;
    std::unordered_map<const Type*, const Type*> metaInfos_;
    std::map<std::pair<std::vector<const Type*>, std::vector<std::string>>, const Type*> blockShapes_;
    std::map<std::vector<const Type*>, const Type*> cFunctions_;
    std::map<std::vector<std::pair<std::string, const Type*>>, const Type*> tuples_;
    std::vector<std::unique_ptr<RecordInfo>> tupleRecords_;
};

bool isTuple(const Type* type);
// A tuple's elements (label "" when unnamed), in order.
std::vector<TupleElement> tupleElements(const Type* tuple);

// A pending container's canonical type once its element type is known; otherwise itself.
const Type* canonical(const Type* type);

bool isInteger(const Type* type);
bool isReal(const Type* type);
bool isNumeric(const Type* type);
bool isVector(const Type* type);
// Reals and vectors of reals: what the floating-point operations take.
bool isFloating(const Type* type);
bool isBlock(const Type* type);
bool isClass(const Type* type);
// `Self` or `Self?`.
bool isSelfType(const Type* type);
bool isBlank(const Type* type);
// A blank with a class: `requires M: View { … }`.
bool isBlankClass(const Type* type);
bool isOptional(const Type* type);
bool isEnum(const Type* type);
bool isPayloadEnum(const Type* type);
bool isSubrange(const Type* type);
bool isString(const Type* type);
bool isStringView(const Type* type);
// array, dictionary, hashtable and non-bitmask set: heap buffers with value semantics.
bool isDynamicContainer(const Type* type);
// A `set` of enum members, stored as a bitmask.
bool isBitSet(const Type* type);
// Ordinal types: enums and enum subranges.
bool isOrdinal(const Type* type);
// Class/protocol instances and optionals of them: identity, may be nil.
bool isReference(const Type* type);
// Values held by one reference-counted pointer: references (nil = null), strings
// and dynamic containers (empty = null).
bool isManaged(const Type* type);
// Values that need retain/release when copied or dropped (managed values,
// and aggregates that contain them).
bool needsCleanup(const Type* type);
// A payload enum's first member whose payload needs cleanup, else null.
const EnumMemberInfo* managedPayload(const Type* type);
// A payload `=` can compare: numbers, bool, char, enums, strings, references and words by
// identity, optionals of those, payload enums whose payloads all are (proposals §3.8).
bool payloadComparable(const Type* type);
// A payload enum's first member whose payload `=` can't compare, else null.
const EnumMemberInfo* uncomparablePayload(const Type* type);
// What printString and interpolation take: numbers, bool, char, enums, strings, and
// payload enums whose payloads all are.
bool isPrintable(const Type* type);
const EnumMemberInfo* unprintablePayload(const Type* type);
// A tuple's first element `=` can't compare / printString can't print, else null.
const FieldInfo* uncomparableElement(const Type* tuple);
// Can be a hashtable key and a set element, and has `hash`.
bool canBeKey(const Type* type);
const FieldInfo* unprintableElement(const Type* tuple);
// Zeroed bytes are a valid value: not an object, block, Class, task or never-null word,
// nor a payload enum whose first member carries one.
bool hasZeroValue(const Type* type);
// An optional held as {present: i1, value}: every optional except class and pointer optionals.
bool isValueOptional(const Type* type);
bool isPointer(const Type* type);
bool isSlice(const Type* type);
bool isCFunction(const Type* type);
bool isOpaque(const Type* type);
// `Class of: C`, not the plain `Class`.
bool isClassValue(const Type* type);
bool isTask(const Type* type);
bool isTaskPool(const Type* type);
bool isSemaphore(const Type* type);
// TaskPool and Semaphore: runtime objects held by one reference-counted pointer.
bool isRuntimeHandle(const Type* type);
bool isPort(const Type* type);
// Never null and with no default (pointers, C functions): records and fixed arrays hold optional ones.
bool isNonNullWord(const Type* type);
// "pointer", "C function" or "handle", for messages.
const char* nonNullWordName(const Type* type);
// What can cross a C boundary (design §6.6): integers, reals, bool, char, enums,
// records of plain data, pointers, C functions, and optional pointers and C functions.
bool isCType(const Type* type);
// An optional held as one nullable word (nil = null): optionals of classes and of pointers.
bool isWordOptional(const Type* type);
// 16 for `pointer to: uint16` (or its optional), 8 for `pointer to: uint8`, else 0: the C
// parameters a string converts to when a C function pointer is called.
int cTextUnits(const Type* type);
// What a pointer or slice may point at: plain data, never anything reference counted.
bool isPointee(const Type* type);
bool isValueType(const Type* type);
bool sameBlockShape(const Type* a, const Type* b);
std::string blockTypeName(const Type* type);
// Its name as another type's part: `[array of: int32]`. Only a type message needs the brackets.
std::string groupedTypeName(const Type* type);
// Subranges behave as their base type in arithmetic and comparisons.
const Type* decay(const Type* type);

// Lossless implicit conversions only: wider integer of compatible signedness,
// real32 -> real64, subrange -> its base, T -> T?, or identity.
bool canWiden(const Type* from, const Type* to);

// The type both operands widen to, or nullptr.
const Type* commonType(const Type* a, const Type* b);

bool integerFits(uint64_t magnitude, bool negative, const Type* type);

std::string typeName(const Type* type);

}
