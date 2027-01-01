#pragma once

// The analyzer's implementation class, shared by its source files
// (analyzer.cpp, analyzerTypes.cpp, analyzerContainers.cpp). Not part of the
// library's public interface; tools use analyzer.h and the SemanticModel.

#include "abi.h"
#include "analyzer.h"
#include "builtinMessages.h"

#include <array>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bob::sema::detail {

using namespace bob::ast;

// How a number of type `from` is made a `to`, in quotes: 'asInt32', 'value', or 'PhysAddr fromValue: n'.
std::string conversionHint(const Type* from, const Type* to);
bool isArithmeticOperator(std::string_view op);
bool isBitwiseOperator(std::string_view op);
bool isComparisonOperator(std::string_view op);
bool hasAttribute(const Node* node, std::string_view name);
// `@[name: "text"]`'s text, or "".
std::string stringAttribute(const Node* node, std::string_view name);
// The bare literal a constant with no written type is (`@[constant] WM_PAINT := 15;`), or null.
const Node* literalConstantValue(const ConstantInfo* constant);
// Number of arguments for `value`, `value:`, `value:value:` ...; -1 otherwise.
int valueSelectorArity(const std::string& selector);
// `width:height:` for a block labelled width and height.
std::string labelSelector(const std::vector<std::string>& labels);
// `ifNil:ifNotNil:` -> {"ifNil:", "ifNotNil:"}.
std::vector<std::string> selectorParts(const std::string& selector);
// Setters (`p count := v`) have the selector `count:=`.
bool isSetterSelector(const std::string& selector);
std::string setterField(const std::string& selector);
// The value of `bits`, two's complement in `storage`.
int64_t signedValue(uint64_t bits, const Type* storage);

// An inlined block being checked (D4: a function whose code stays in place), or the body of
// a for-do loop, whose `return` leaves through the loop to the function around it.
enum class InlinedKind { ifNil, loop, other, forBody };
struct InlinedBlock {
    const BlockLiteral* literal = nullptr;
    const KeywordSend* send = nullptr;
    InlinedKind kind = InlinedKind::other;
    bool statement = false;
    bool forFix = false;
    ForDoInfo* forDo = nullptr;
};

// The locals narrowed at a point, each with the classes and protocols its object is known to support.
using NarrowSet = std::unordered_map<const LocalInfo*, std::vector<const Type*>>;

// Where the statements being checked run: the message body or a block function.
// Inlined blocks keep the context of the code around them.
struct FunctionContext {
    MessageInfo* message = nullptr;
    BlockInfo* block = nullptr;
    std::vector<LocalInfo*>* locals = nullptr;
    bool allowReturn = true;
    int loopDepth = 0;
    // In a block function `return` leaves the block: blockResult is its result type, or
    // null while that's inferred, and then blockReturns collects what each return gives.
    bool returnsFromBlock = false;
    const Type* blockResult = nullptr;
    std::vector<std::pair<const Node*, const Type*>>* blockReturns = nullptr;
    // While blockResult is inferred: the type the code around would like (literals adopt it).
    const Type* blockHint = nullptr;
    // While blockResult is inferred: for-do loops' result variables, typed once it's known.
    std::vector<LocalInfo*>* forDoResults = nullptr;
    // Compile-time code: @[compiletime] messages, expressions and blocks, constants.
    bool compileTime = false;
    // Checking the message's `error { }` section (design §5.6 item 4).
    bool inErrorSection = false;
    // The error an `error { }` section (or a guard's) is handling, as the code here sees it:
    // in a `case` entry that names a type, the entry's own. A bare `fail;` passes it on.
    const LocalInfo* caught = nullptr;
    // Checking a `pre` (1) or `post` (2) section (design §5.6 item 3), its guard's
    // `error { }` block (inGuard), whether its checks are compiled, and the guard.
    int contractPart = 0;
    bool inGuard = false;
    // Inside a `defer` body (design §5.6 item 4.6): nothing in it may leave the scope.
    int inDefer = 0;
    // Inside an `ifFailed { }` block: a `fail` there passes a failure on (error-return traces).
    int inFailureHandler = 0;
    bool checksEnabled = true;
    const BlockLiteral* guardBlock = nullptr;
    const LocalInfo* guardLocal = nullptr;
    // Flow narrowing (docs/semantics.md "Flow narrowing"): the locals known to hold a value here,
    // and what `supports:` proved of their objects; the names never narrowed in this message
    // (assigned by a block that runs as its own function, or whose address is taken); and, per
    // enclosing send with block arguments, the state each of its inlined blocks starts from.
    NarrowSet narrowed;
    std::unordered_set<std::string> neverNarrow;
    std::vector<NarrowSet> branchStarts;
    const std::vector<Node*>* statements = nullptr;   // the list being checked, for `defer`
    // The inlined blocks around the statement being checked, innermost last.
    std::vector<InlinedBlock> inlinedBlocks;
    // On the side of a decided condition that never runs, and the generic copy whose code that is (analyzerDecided.cpp).
    bool isUnused = false;
    const GenericCopy* unusedCopy = nullptr;
};

// What a condition proves when it's true and when it's false.
struct NarrowFact {
    const LocalInfo* local = nullptr;
    // The class or protocol it supports; null when all that's known is that it holds a value.
    const Type* supports = nullptr;
};

struct NarrowFacts {
    std::vector<NarrowFact> whenTrue;
    std::vector<NarrowFact> whenFalse;
};

// Which objects the entries of a class `case` have taken so far (analyzerClassCase.cpp). `known` is what
// the subject's type and earlier tests say the object is.
class ClassCoverage {
public:
    enum class Reach { never, taken, some };

    ClassCoverage(const SemanticModel& model, const std::vector<const Type*>& known);
    // Whether an entry for `label` would get any object.
    Reach reach(const ClassInfo* label) const;
    void take(const ClassInfo* label);
    // The entry that takes every `info`, or null.
    const ClassInfo* takenBy(const ClassInfo* info) const;
    std::vector<const ClassInfo*> missing() const;
    // A class this unit doesn't know about could still come.
    bool isOpen() const;
    // Empty when everything is covered.
    std::string describeMissing() const;
    std::string describeKnown() const;

private:
    bool isTaken(const ClassInfo* info) const;
    bool isPossible(const ClassInfo* info) const;
    bool hasUnseen(const ClassInfo* info) const;

    const SemanticModel& model_;
    std::vector<const ClassInfo*> known_;
    std::vector<const ClassInfo*> labels_;
};

// Escape analysis and stack placement (analyzerEscape.cpp); runs on a complete model.
void analyzeEscapes(SemanticModel& model, DiagnosticEngine& diagnostics);
// `sema.blockHoldsSelf` (analyzerKeptBlocks.cpp): what each message stores in its receiver, and blocks that hold
// `self` while it holds them. `text` is the unit's source, for the fixes.
void findKeptBlocks(SemanticModel& model, DiagnosticEngine& diagnostics, std::string_view text, bool isBlockCheck);
// `@[noalloc]` (analyzerEffects.cpp, proposals §1): every message's allocation effect, the
// errors for those that promise none, and the borrowed functions. Runs after analyzeEscapes;
// `reported` are handlers that already have an interrupt error.
void analyzeEffects(SemanticModel& model, DiagnosticEngine& diagnostics, const std::unordered_set<const MessageInfo*>& reported);

// `array`, `set` and the like, which `of:` or `keys:values:` fills in.
bool isTypeWord(const std::string& name);

class Analyzer {
public:
    Analyzer(SemanticModel& model, DiagnosticEngine& diagnostics, AnalyzeOptions options = {})
        : model_(model), types_(model.types), diagnostics_(diagnostics), options_(std::move(options)), unitProgram_(&model.program)
    {
    }

    void run(const Unit* unit);
    // After it: what tools ask the model for besides (AnalyzeOptions::forTools).
    void describeForTools();

private:
    void error(SourceRange range, const char* code, const std::string& message, std::vector<FixIt> fixes = {})
    {
        if (range.copy == 0 && lookupCopy_ != nullptr) {
            range.copy = lookupCopy_->number;   // a range made from parts of the copy's
        }
        diagnostics_.error(range, code, message, std::move(fixes));
    }
    void error(const Node* node, const char* code, const std::string& message) { error(node->range, code, message); }
    void unsupported(const Node* node, const std::string& what, const char* when)
    {
        unsupported(node->range, what, when);
    }
    void unsupported(SourceRange range, const std::string& what, const char* when)
    {
        error(range, "sema.unsupported", what + " isn't supported yet (planned for " + when + ")");
    }
    // A known attribute where it isn't taken; an unknown name is sema.unknownAttribute instead.
    void misplacedAttribute(const Attribute* attribute, const std::string& what);

    void collect(const Unit* unit);
    void declareRecord(const RecordDecl* decl);
    void resolveRecord(RecordInfo* record);
    void declareProgramMessages(const ExtendsDecl* decl);
    void declareMessage(const MessageDecl* decl);
    // Extensions (design §4.8, analyzerExtensions.cpp): `extends T` for any type but a
    // class of the same unit; collected first, declared once every type is resolved.
    struct PendingExtension {
        const ExtendsDecl* decl = nullptr;
        ModuleInfo* module = nullptr;
        bool exporting = false;
        std::string space;
        const GenericCopy* copy = nullptr;   // of an `extends` in a generic block
    };
    void declareExtensions();
    void declareExtension(const ExtendsDecl* decl);
    void declareExtensionMessage(ExtensionInfo* extension, const MessageDecl* decl);
    std::string extensionProblem(const Type* type) const;
    bool builtinUnderstands(const Type* type, const std::string& selector, bool classSide) const;
    // The extension message `selector` for this receiver, called directly; null if none.
    const Type* checkExtensionSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments,
                                   SourceRange selectorRange);
    const FieldInfo* extensionSelfField(const MessageInfo* message, const std::string& name) const;

    void declareClass(const ClassDecl* decl);
    // `@[reflect: level]`; false (with an error) if the value isn't a level.
    bool reflectAttribute(const Attribute* attribute, ReflectLevel& level);
    // `@[align: n]`; false (with an error) if n isn't a power of two from 1 to 4096.
    bool alignAttribute(const Attribute* attribute, uint64_t& align);
    // `@[bits: n]` on a record field: its width, and whether it shares the previous field's unit.
    void assignBitField(const Attribute* attribute, const RecordInfo* record, FieldInfo& info, size_t ownFields);
    // A literal stored in a bit-field must fit its width (other values are checked when stored).
    void checkBitFieldLiteral(const Node* value, const FieldInfo* field);
    // Storage that is only 16-byte aligned (objects, container buffers, boxes) can't hold `type`
    // when it needs more; false (with an error at `site`).
    bool fitsHeapAlignment(const Node* site, const Type* type, const std::string& what);
    void checkCapturedAlignment();
    void resolveClass(ClassInfo* info);
    void declareClassMembers(ClassInfo* info, const std::vector<Node*>& members);
    void addProtocols(ClassInfo* info, const std::vector<Node*>& names);
    MessageInfo* declareMethod(ClassInfo* info, const MessageDecl* decl, bool isPrivate = false);
    bool checkSetterDecl(const MessageDecl* decl, bool isStatic);
    bool refuseReserved(const MessageDecl* decl);
    // Gives each public field that a subclass has a message for its accessor as a message, so
    // sends through the base class reach the subclass's.
    void addOverriddenAccessors(ClassInfo* info);
    bool isOverriddenBelow(const ClassInfo* info, const MessageInfo* target) const;
    const FieldInfo* accessorFieldFor(const ClassInfo* info, const MessageInfo* required) const;
    void addFieldAccessor(ClassInfo* info, const std::string& selector, const FieldInfo* field);
    const FieldInfo* accessorFieldOf(const ClassInfo* info, const std::string& selector) const;
    void reportSetterSyntax(SourceRange selectorRange, const std::string& name);
    void declareParams(MessageInfo* message, const MessageDecl* decl);
    void completeClasses();
    void completeClass(ClassInfo* info);
    // The same for its class-side messages: overrides are checked, then the class table's slots.
    void completeClassSide(ClassInfo* info);
    // Whether `message` may replace `inherited`; reports why not.
    void checkOverride(const MessageInfo* message, const MessageInfo* inherited);
    bool protocolExtends(const ClassInfo* protocol, const ClassInfo* base) const;
    void checkAttributeNames(const Node* node, NodeSet& seen);
    // Construction (analyzerConstruction.cpp).
    MessageInfo* declareInit(ClassInfo* info, const MessageDecl* decl, bool isStatic);
    MessageInfo* declareDestroy(ClassInfo* info, const MessageDecl* decl, bool isStatic);
    void addCopyMessage(ClassInfo* info);
    // Whether `x: C;` can build one with every field defaulted; marks required fields.
    bool resolveDefaultable(ClassInfo* info);
    // `toSelf`: sent to `self` or `super` in a class-side message. `varies`: `info` or a class below it is constructed.
    const Type* checkConstructor(const Node* send, ClassInfo* info, const std::string& selector, const std::vector<Node*>& arguments,
                                 SourceRange selectorRange, bool toSelf, bool varies);
    std::string missingConstructorFields(const ClassInfo* info, const std::vector<const FieldInfo*>& given) const;
    const Type* checkClassValueSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments,
                                    SourceRange selectorRange);
    bool checkSameBelow(const ClassInfo* receiving, const MessageInfo* target, SourceRange selectorRange);
    bool checkBuildsBelow(const Node* send, const ClassInfo* receiving, const std::string& selector, SourceRange selectorRange);
    void reportUnbuildableValue(SourceRange selectorRange, const ClassInfo* receiving, const std::string& selector, const HiddenSubclasses::Refusal& refusal);
    // A constructor message has a bit for each field.
    static constexpr size_t kMaxConstructorFields = 64;
    const Type* classValueOf(const Type* classType) const;
    // The type of a class's name used as a value: a plain `Class` for an abstract one, which no `Class of:` can hold.
    const Type* namedClassValue(const Node* name, const Type* classType);
    const Type* classNameValue(const Node* node, const Type* type);
    // ClassInfo::hidden, for the interface; and from an imported class's `@[subclassed:]` and `@[unsendable:]`.
    void describeHiddenSubclasses();
    void readHiddenSubclasses(ClassInfo* info, const ClassDecl* decl);
    // Which class-side messages can't construct which of the unit's classes (ClassInfo::unbuildable),
    // and the sends that would (`classSends_`).
    void checkUnbuildable();
    void checkUnusedLocals();
    void checkConstantTraps();
    void refuseDropped(const Node* expression, const Type* type);
    void checkReplacements(const ClassInfo* receiving, const MessageInfo* target);
    std::unordered_set<const MessageInfo*> clashing_;   // reported by checkReplacements
    // Of an imported class: its module's `@[unbuildable: "make: sound;named: breed, age"]`.
    void readUnbuildable(ClassInfo* info, const ClassDecl* decl);
    std::string missingFields(const ClassInfo* info, const MessageInfo* target, bool* needsClass = nullptr) const;
    // "'Shape' is abstract: 'area' has no body"; only for an abstract class.
    std::string abstractText(const ClassInfo* info) const;
    void answerWithAccessors(ClassInfo* info);
    // `x: C;`: checks that C can be default-constructed and records it.
    void checkDefaultObject(const VariableDecl* decl, const Type* type);
    // `@[stack]` / `@[heap]` on a statement: only on declarations that create an object.
    void checkPlacementAttributes(const Node* statement);
    void checkFieldInitializers(ClassInfo* info);
    bool sameType(const Type* a, const Type* b) const;
    bool sameSignature(const MessageInfo* a, const MessageInfo* b) const;
    const Type* checkInstanceSend(const Node* send, const Node* receiverNode, const Type* receiver, const std::string& selector,
                                  const std::vector<Node*>& arguments, SourceRange selectorRange);
    const Type* checkClassSideSend(const Node* send, const Node* receiverNode, const ClassInfo* info, const std::string& selector,
                                   const std::vector<Node*>& arguments, SourceRange selectorRange);
    // In a class-side message, whether `node` is `self` or `super`: the class it was sent to.
    bool isReceivingClass(const Node* node) const;
    const Type* checkReferenceComparison(const BinarySend* send, const Type* left);
    const Type* checkInlinedIfNil(const KeywordSend* send, const Type* receiver, const Type* expected);
    const FieldInfo* selfField(const std::string& name);
    // `receiver` is the object the field is reached on.
    bool canAccessField(const FieldInfo* field, const Node* receiver) const;
    // Whether code here may change `field`, reached on `holder` (null: by its bare name).
    bool canSetField(const FieldInfo* field, const Node* holder) const;
    // Reports a change to a readable field by code that may only read it.
    bool refuseReadOnlyField(const Node* at, const FieldInfo* field, const Node* holder);
    std::string onlyReadableText(const FieldInfo* field) const;
    std::string privateReach(const ClassInfo* declaring) const;
    ClassInfo* currentClass() const { return context_.message != nullptr ? context_.message->owner : nullptr; }
    // Records what it answers in `model_.typeNodes`.
    const Type* resolveType(const Node* node);
    const Type* resolveTypeNode(const Node* node);
    const Type* resolveBlockType(const BlockType* block);
    const Type* resolveTupleType(const TupleType* tuple);
    bool checkTupleElementType(const Node* at, const Type* type);
    const Type* checkTupleLiteral(const Node* literal, const std::vector<Node*>& elements, const std::vector<std::string>* labels,
                                  const Type* expected);
    std::string labelOrder(const Type* tuple) const;
    const Type* checkTupleBinary(const BinarySend* send, const Type* left);
    bool matchPattern(const Node* site, const std::vector<Node*>& pattern, const Type* value);
    void checkDestructuring(const Destructuring* statement);
    void bindLoopPattern(const ForStmt* statement, const Type* element);
    // Why a type can't cross to C, as a "; …" suffix for sema.notCType (or empty).
    std::string cTypeHint(const Type* type) const;
    bool applyExtern(MessageInfo* message, const MessageDecl* decl);
    // A capture-free block literal where a C function is expected (design §6.6).
    // Reports what only an x86-64 processor has, when the target's is another. The code is checked as usual after it.
    void refuseX64Only(SourceRange range, const std::string& what);
    // Reports a type that crosses to C on Linux or macOS in a way bob doesn't generate (LP §3.5).
    enum class CPlace : uint8_t { ordinary, named, variadic };   // named and variadic: an argument of a variadic function
    void noteCType(const Node* node, const Type* type, CPlace place = CPlace::ordinary);
    void checkCTypes();
    struct CTypeUse {
        SourceRange range;
        const Type* type;
        CPlace place;
    };
    std::vector<CTypeUse> cTypeUses_;
    const Type* checkCFunctionLiteral(const BlockLiteral* block, const Type* cFunction);
    const Type* checkCFunctionInvoke(const Node* send, const Type* cFunction, const std::vector<Node*>& arguments);
    bool requireValueType(const Node* node, const Type* type);
    bool rejectBareBlock(const Node* node, const Type* type, const char* where);
    static bool isOwnershipAttribute(const Attribute* attribute);
    bool refuseHeldBlank(const Node* declaration, const Type* type, const Attribute* attribute);
    // @[atomic], @[mutex] or @[spinLock] (design §10.4 decision 7, §6.8 decision 8).
    static bool isLockAttribute(const Attribute* attribute);
    Ownership ownershipOf(const Node* declaration, const Type*& type, bool inferred);
    OverflowMode overflowFrom(const Node* node, OverflowMode inherited, std::initializer_list<std::string_view> allowed);

    void ensureChecked(MessageInfo* message);
    // Checks the far end of long chains of messages and constants first, so checking what a
    // body uses doesn't recurse the whole way.
    void checkLongChains();
    // Every step that can lead to another declaration or a deeper expression counts here, so
    // the stack is bounded whatever they add up to (docs/semantics.md "Limits").
    static constexpr int kMaxDepth = 1200;
    int depth_ = 0;
    bool tooDeepReported_ = false;
    class DepthScope {
    public:
        // `steps`: about how much stack it takes, next to checking one expression.
        DepthScope(Analyzer& analyzer, SourceRange range, int steps = 1) : analyzer_(analyzer), steps_(steps)
        {
            analyzer_.depth_ += steps_;
            if (analyzer_.depth_ > kMaxDepth) {
                analyzer_.reportTooDeep(range);
            }
        }
        ~DepthScope() { analyzer_.depth_ -= steps_; }
        explicit operator bool() const { return analyzer_.depth_ <= kMaxDepth; }
        DepthScope(const DepthScope&) = delete;
        DepthScope& operator=(const DepthScope&) = delete;

    private:
        Analyzer& analyzer_;
        int steps_;
    };
    void reportTooDeep(SourceRange range);
    void checkMessage(MessageInfo* message);
    void finalizeInferredBlocks(MessageInfo* message);
    void checkStatements(const std::vector<Node*>& statements);
    void checkGroup(const Node* group);
    void checkStatement(const Node* statement);
    void checkAssignment(const Assignment* assignment);
    void checkReturn(const ReturnStmt* statement);
    void checkBlockReturn(const ReturnStmt* statement);
    const Type* finishBlockResult(const BlockLiteral* block, const Type* declared, bool wantsValue,
                                  const std::vector<std::pair<const Node*, const Type*>>& returns, const char* wants = "gives the send's value");
    bool hasNoEffect(const Node* expression) const;
    const InlinedBlock* innermostInlined() const;
    void checkFor(const ForStmt* statement);
    void checkForDo(const ForStmt* statement, const Type* subjectType, const Type* declared);
    const Type* checkForDoBody(const BlockLiteral* block, BlockInfo* info, const Type* expected, ForDoInfo* forDo);
    void noteForDoReturn(bool hasValue);
    void checkCase(const CaseStmt* statement);
    void checkCondition(const Node* condition, const char* statement);

    const Type* check(const Node* expression, const Type* expected);
    const Type* checkIntegerLiteral(const IntegerLiteral* literal, const Type* expected);
    const Type* checkRealLiteral(const RealLiteral* literal, const Type* expected);
    const Type* checkIdentifier(const Identifier* identifier, const Type* expected);
    const Type* checkFieldAccess(const FieldAccess* access);
    const Type* checkUnary(const UnarySend* send, const Type* expected);
    // The core: the scalar types' messages (analyzerCore.cpp).
    void loadCore(const Unit* user);
    bool loadContainers();
    bool declareCoreMessage(const Type* type, const MessageDecl* decl);
    const Type* checkCoreSend(const Node* send, const Type* type, const std::string& selector, bool classSide = false);
    const Type* checkCoreOperator(const BinarySend* send, const Type* type);
    const Type* checkBinary(const BinarySend* send, const Type* expected);
    const Type* checkKeyword(const KeywordSend* send, const Type* expected);
    const Type* checkKeywordSend(const KeywordSend* send, const Type* expected);
    using OperandChecks = std::unordered_map<const Node*, std::pair<const Type*, const Type*>>;
    // Per operand of the operator chain being checked: the type expected of it and the one it has.
    OperandChecks* operandChecks_ = nullptr;
    const Type* checkOperand(const Node* node, const Type* expected);
    const Type* checkOperator(const BinarySend* send, const Type* expected);
    const Type* checkOperandPair(const Node* lhs, const Node* rhs, const Type* expected, const char* what, const Node* site);
    void checkArgument(const Node* argument, const Type* parameterType);
    bool requireAssignable(const Node* node, const Type* from, const Type* to, const char* verb);
    bool isUntypedLiteral(const Node* node) const;
    // With no context: the smallest of int32, int64 and uint64 that holds a bare integer
    // literal constant's value (real64 for a real one).
    const Type* literalConstantType(const Node* value);
    // A constant written as a bare literal, `@[constant] WM_PAINT := 15;`, adapts to its
    // context as the literal would.
    const ConstantInfo* literalConstantRef(const Node* node) const;
    const Type* checkLiteralConstant(const Identifier* identifier, ConstantInfo* constant, const Type* expected);
    const Type* remember(const Node* node, const Type* type);
    static constexpr size_t kMaxTypeName = 10000;
    const Type* limitTypeName(const Node* node, const Type* type);
    void addSend(const Node* node, SendKind kind, std::string op, const Type* operandType, const Type* resultType);

    const Type* checkBlockLiteral(const BlockLiteral* block, const Type* expected);
    const Type* checkBlockValue(const std::vector<Node*>& statements, const Type* expected, bool hasExpectation);
    const Type* checkBlockInvoke(const Node* send, const Type* blockType, const std::vector<Node*>& arguments, const Type* expected);
    bool runArguments(const KeywordSend* send, const Type* runnable, std::vector<Node*>& arguments);
    const Type* checkBlockContext(const KeywordSend* send, const Type* expected);
    void reportOldValue(const Node* send, const Type* runnable);
    void reportOldIfTrue(const KeywordSend* send, bool statementForm, bool blockValue);
    bool unify(const Type* pending, const Type* concrete, const Node* site);
    BlockInfo* newBlockInfo(const BlockLiteral* literal, bool inlined);
    const Type* checkInlinedBranch(const Node* argument, const char* selector, const Type* expected, bool asFunction = true);
    // D4: the statements of an inlined block, as a function: `return` leaves it. `result` is
    // its result type (void for none), or null to infer it from its returns; `hint` is the
    // type the code around would like then.
    const Type* checkInlinedBlock(const BlockLiteral* literal, const Type* result, bool wantsValue, const Type* hint,
                                  const InlinedBlock& marker);
    const Type* checkInlinedIf(const KeywordSend* send, const Type* expected);
    const Type* checkInlinedToDo(const KeywordSend* send);
    const Type* checkInlinedTimesRepeat(const KeywordSend* send, const Type* receiver);
    // An inlined block literal with one parameter bound to `elementType` (do:, ifNotNil:, ...).
    bool checkInlinedEach(const KeywordSend* send, const Node* argument, const char* selector, const Type* elementType, bool forFix);

    // flow narrowing of optional locals (analyzerNarrowing.cpp)
    bool narrowable(const LocalInfo* local) const;
    NarrowFacts narrowFacts(const Node* condition) const;
    void addFacts(const std::vector<NarrowFact>& facts);
    void killAssignedIn(const Node* node);
    void beginNarrowingMessage(const Node* body);
    void beginBranch();
    NarrowSet factsAtScopeEnd(const DeferStmt* statement) const;
    void noteAssignment(const LocalInfo* local, const Type* valueType, const Node* value = nullptr);
    // The type a local is read with here: as narrowed, and for its use (`expected`, or the message in `readSelector_`).
    const Type* readLocal(const Node* read, const LocalInfo* local, const Type* expected);
    bool understands(const Type* type, const std::string& selector) const;
    // `obj supports: Barker`.
    const Type* checkSupports(const KeywordSend* send, const Type* receiver);
    bool reportLooseSupports(const KeywordSend* send);
    void checkIfStatement(const IfStmt* statement);
    const Type* checkIfExpression(const IfExpr* expression, const Type* expected);
    const Type* checkCaseExpression(const CaseExpr* expression, const Type* expected);
    // A case entry's body and its else: statements, or for a case expression one arm's value.
    void checkCaseBody(const CaseStmt* statement, const std::vector<Node*>& statements);
    void checkCaseElse(const CaseStmt* statement);
    // One arm of an if/case expression: its value's type, or null for a `fail` (it leaves).
    const Type* checkValueArm(const Node* arm, const Type* expected);
    // The type the arms give together; reports at `at` when they have none.
    const Type* armsType(const Node* at, const std::vector<std::pair<const Node*, const Type*>>& arms, const Type* expected,
                         const char* what);
    void checkLoopStatement(const Node* statement);
    const Type* checkLogical(const BinarySend* send, const std::string& op);
    void closeClosure(const BlockLiteral* block);
    bool leavesPath(const Node* statement) const;
    bool leavesPath(const std::vector<Node*>& statements) const;

    // enums, subranges, named types, optionals of values (analyzerTypes.cpp)
    void declareEnum(const EnumDecl* decl);
    void resolveEnum(EnumInfo* info);
    void resolvePayloadEnum(EnumInfo* info, const Type* declaredTag);
    // Finds records and payload enums that hold themselves by value, or hold too much.
    void checkValueTypes(bool withRecords);
    std::string notOrdinalReason(const EnumInfo* info, const std::string& what) const;
    // A payload enum, fixed array, tuple, task, pool or semaphore that zeroed bytes aren't a value of, so it has to be given one.
    static bool needsFirstValue(const Type* type);
    // Why: only for a type that `needsFirstValue`.
    std::string noDefaultReason(const Type* type);
    // `type` with every part that has no default made optional: 'array of: Car? by: [0 to: 3]'.
    const Type* withOptionalParts(const Type* type);
    void declareNamedType(const TypeAliasDecl* decl);
    const Type* resolveNamedType(NamedTypeInfo* info);
    const Type* resolveTypeMessage(const TypeMessage* message, const std::string& name);
    const Type* resolveSubrange(const Node* lowNode, const Node* highNode, const Node* storageNode, const std::string& name, const Node* site);
    // A constant in a type (analyzerTypeConstants.cpp): `64`, `SIZE - 1`, `Color red`, `true`. The type of a
    // whole number is int64. Null when it isn't one, which is reported.
    struct TypeConstant {
        const Type* type = nullptr;
        int64_t value = 0;
        // Whether the value is known: it isn't when a block checked on its own uses its value parameters.
        bool isKnown = true;
    };
    std::optional<TypeConstant> typeConstant(const Node* node);
    std::optional<TypeConstant> foldConstant(const Node* node, const Node*& at, std::string& why);
    static std::string constantText(const Node* node);
    // `a op b` for one of `+ - * / %`, rounding toward zero. Null when an int64 can't hold it; `b` isn't 0 for `/` and `%`.
    static std::optional<int64_t> foldArithmetic(char op, int64_t a, int64_t b);
    // `SIZE`, `net.SIZE`, whichever way the parser read it; empty for anything but a name.
    static std::string constantName(const Node* node);
    const GenericArgument* valueOfBlank(const ConstantInfo* constant) const;
    // The value of an already-checked constant expression (integer literal or enum member).
    bool constantBits(const Node* node, uint64_t& bits) const;
    const Type* checkMetaUnary(const UnarySend* send, const Type* meta);
    const Type* checkMetaKeyword(const KeywordSend* send, const Type* meta, const Type* expected);
    const Type* checkValueUnary(const UnarySend* send, const Type* receiver);
    const Type* checkValueKeyword(const KeywordSend* send, const Type* receiver, const Type* expected);
    const Type* checkBitSetBinary(const BinarySend* send, const Type* left);
    const Type* checkPayloadEnumBinary(const BinarySend* send, const Type* left);
    const Type* checkOptionalComparison(const BinarySend* send, const Type* left);
    const Type* checkArrayLiteral(const ArrayLiteral* literal, const Type* expected);
    // The element type a `for` loop or `do:` visits for an ordinal iterable, or null.
    const Type* checkOrdinalIterable(const Node* iterable);
    // Checked conversion into a subrange (`pct := n`), validated at run time.
    bool isCheckedConversion(const Type* from, const Type* to) const;
    void checkEnumCase(const CaseStmt* statement, const Type* subject);
    void checkPayloadEnumCase(const CaseStmt* statement, const Type* subject);
    // `case e of { IoError: { … } }` on a caught error: each arm names a type (analyzerFailures.cpp).
    const LocalInfo* caughtErrorCase(const CaseStmt* statement);
    void checkErrorTypeCase(const CaseStmt* statement, const LocalInfo* caught);
    // `caught` is the error the case tells apart, null for any other object.
    void checkClassCase(const CaseStmt* statement, const Type* subject, const LocalInfo* caught);
    const Type* caseLabelType(const Node* label);
    void reportTakenLabel(const Node* label, const ClassInfo* info, const ClassCoverage& coverage);
    LocalInfo* bindCaseObject(const BlockLiteral* body, const Type* named, const std::vector<const Type*>& known);
    // Fixes `sectionErrorType` once the body has been checked.
    void settleSectionErrors(MessageInfo* message);
    static std::string errorTypeList(const Type* errorUnion);
    void bindCasePayload(const BlockLiteral* body, const std::vector<const EnumMemberInfo*>& labels, const EnumInfo* info);
    const EnumMemberInfo* payloadEnumMember(const Node* node, const Type* enumType, bool caseLabel);
    bool isAssignableTarget(const Node* node) const;
    // @[mutating] messages (analyzerPlaces.cpp): where the attribute may go, `self := v`, and
    // whether what one is sent to can be changed (empty: yes, otherwise why not).
    bool checkMutatingDecl(const MessageDecl* decl, const Type* type, bool isStatic);
    void refuseMutating(const MessageDecl* decl);
    void refuseOverride(const MessageDecl* decl, const std::string& why);
    // `@[open]` on a class or message (docs/semantics.md "Open classes").
    void applyOpen(ClassInfo* info, const Attribute* attribute);
    void applyOpen(MessageInfo* message, const MessageDecl* decl);
    // Once its superclass is done: which messages are open without saying so, and what that fixes.
    void settleOpen(ClassInfo* info);
    // A class of another module lets only its open messages be overridden; reports one that isn't.
    bool refusesOverride(const ClassInfo* info, const MessageInfo* message);
    // Class-side messages of another module's class, which it may send to this one, must be able to build one.
    void checkBuildsForSuperclass(const ClassInfo* info);
    // What a class-side message does with the class it's sent to, from an interface's `@[receiver:]`.
    void readReceiverUses(MessageInfo* message, const MessageDecl* decl);
    // "declared '@[fails: T]'", or that it declares none.
    std::string declaredFailure(const MessageInfo* message) const;
    FixIt overrideFix(const MessageDecl* decl) const;
    bool supertypesResolved(const ClassInfo* info) const;
    void checkOverrideMark(const ClassInfo* info, const MessageInfo* message);
    void checkSelfAssignment(const Assignment* assignment);
    void checkMutatedPlace(const Node* send, const Node* receiver, const std::string& selector, const Type* changes);
    // `n incr`, `n decr: 2` on a number, subrange or enum; null when it's another send.
    const Type* checkStep(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments);
    std::string placeProblem(const Node* node) const;
    // `position` in `p position moveBy: 3`: finds how the changed value is stored
    // (SemanticModel::writeBacks). Answers why it can't be, or "".
    std::string prepareWriteBack(const UnarySend* accessor);
    // The receiver of a built-in send that changes it, such as `add:`.
    void checkChangedContainer(const Node* receiver, const std::string& selector, const char* what);
    MessageInfo* extensionMessage(const Type* receiver, const std::string& selector) const;
    // Stand-ins for the value a write-back passes to the setter.
    std::unordered_set<NodeId> changedValues_;
    // The `self` a node names or reads a field of, in an extension of a value type; else null.
    const LocalInfo* valueSelf(const Node* node) const;
    // Fills SemanticModel::heldReads, for the unit and the classes copied from its generic blocks.
    void findHeldReads();
    // The type an untyped literal adopts from what is expected (unwrapping T?).
    const Type* literalExpectation(const Type* expected, bool isRealLiteral) const;

    // modules (analyzerModules.cpp)
    void loadImports(const std::vector<Import*>& imports, const std::string& directory, const ModuleInfo* importer);
    // `@[links: "user32, gdi32"]` on the unit: the import libraries it needs linked.
    void linksAttribute(const Attribute* attribute, std::vector<std::string>& links);
    ModuleInfo* loadModule(const Import* import, const std::string& directory, const ModuleInfo* importer);
    bool readInterface(ModuleInfo& module, const std::filesystem::path& path);
    void checkCompiler(const Import* import, const Unit* unit, const ModuleInfo& module);
    // The unit's items with `interface { }` / `implementation { }` sections and
    // namespaces flattened out (design §11.5a).
    struct UnitItem {
        const Node* node = nullptr;
        bool inInterface = false;
        std::string space;
    };
    std::vector<UnitItem> unitItems(const Unit* unit);
    void flattenItems(const std::vector<Node*>& nodes, bool inInterface, const std::string& space, bool sectionsAllowed, bool moduleUnit,
                      std::vector<UnitItem>& out);
    // generics (analyzerGenerics.cpp, docs/bob-proposal-generics.md)
    // A class, record, enum or `extends` in a generic block. `isBuilt` is false when the block has something that
    // isn't supported yet or is wrong (reported there), so its uses add no errors.
    struct GenericItem {
        const GenericDecl* block = nullptr;
        bool isBuilt = false;
        // Where the block is, how far its lines in an interface file are from those in the source, and what its unit says about it.
        Origin origin;
        int64_t lineShift = 0;
        GenericSettings settings;
    };
    struct GenericType : GenericItem {
        const Node* decl = nullptr;
        std::string name;
    };
    struct GenericExtension : GenericItem {
        const ExtendsDecl* decl = nullptr;
        std::set<std::string> inTarget;     // the blanks the receiver fills in; arguments do the others
        const GenericCopy* own = nullptr;   // the one for its block's own blanks, while the blocks are checked
    };
    std::vector<GenericItem*> genericItems() const;
    void declareGeneric(const GenericDecl* decl);
    // An `interface` section's block: its source, for the unit's own interface file; what one read from there says.
    void exportGeneric(const GenericDecl* decl);
    void readImportedGeneric(const GenericDecl* decl, GenericItem& generic);
    // The text fix-its are made from; empty for another module's code, which this unit can't fix.
    std::string_view sourceText() const { return options_.source != nullptr && lookupModule_ == nullptr ? options_.source->text() : std::string_view{}; }
    GenericSettings unitSettings() const;
    // The settings of the code being declared or checked: another module's generic class keeps its module's.
    GenericSettings settings() const { return lookupCopy_ != nullptr ? lookupCopy_->settings : unitSettings(); }
    // Fills in every `Vector of: T` written in the unit or interface being collected, and in the copies
    // that makes, before classes are resolved: from there on a copy is one more class.
    void fillInGenerics(const std::vector<UnitItem>& items);
    void fillInUses(const Node* root);
    // The same in the copies made since, and in those that makes.
    void fillInCopies();
    // Classes first needed by an `extends` that a message's code uses: takes them through what the others have been.
    void finishLateClasses();
    // Which copies every unit that makes them makes alike (ClassInfo::isShared).
    void shareCopies();
    void shareCopy(const GenericCopy* copy);
    // `requires` is met by a message only this unit's code can see: the type and the message, or empty.
    std::string privatelyMet(const GenericCopy* copy);
    void findPrivateExtensions();
    void refuseInherited(const ClassInfo* info, const ClassInfo* parent);
    // A type an interface can mention: built in, imported, or in the interface section; containers of those.
    bool isInterfaceType(const Type* type) const;
    // A generic class filled in, in `type`, or with `isAny` a record or enum too; null when there's none.
    static const GenericCopy* filledInPart(const Type* type, bool isAny);
    const Type* fillInGeneric(const TypeMessage* use);
    // The types of the blocks' value parameters; a block with one that can't be is no longer built.
    void resolveValueParams(const std::vector<UnitItem>& items);
    // What `of:` writes for each parameter, in the parameters' order; false (reported) if that's wrong.
    bool givenArguments(const TypeMessage* use, const GenericType& generic, std::vector<const Node*>& given);
    bool genericArguments(const TypeMessage* use, const GenericType& generic, std::vector<GenericArgument>& arguments);
    bool valueArgument(const Node* node, const GenericParam* param, GenericArgument& argument);
    void addBlank(GenericCopy* copy, const GenericParam* param, GenericArgument& argument);
    // The one class, record or enum of these types, made on first need; null when there are too many.
    enum class CopyFor { use, block, firstOfBlock };
    const GenericCopy* copyType(const Node* use, const GenericType& generic, const std::vector<GenericArgument>& arguments, CopyFor purpose = CopyFor::use);
    // A copy that has its blanks, numbered, but nothing copied yet; null when there are too many.
    GenericCopy* newCopy(const Node* use, const GenericItem& generic, const Node* pattern, const std::vector<GenericArgument>& arguments,
                         const std::string& name, CopyFor purpose);
    // `extends array of: T` (analyzerGenericExtensions.cpp).
    void declareGenericExtension(const GenericDecl* block, const ExtendsDecl* decl);
    bool checkExtensionTarget(const GenericExtension& extension);
    const GenericType* genericIn(const std::string& name, const GenericItem& item);
    void findFilledBlanks(const Node* target, const GenericItem& item, std::set<std::string>& found);
    // Fills in `arguments` so that `target` is `type`; false if none do.
    bool matchTarget(const Node* target, const Type* type, const GenericItem& item, std::vector<GenericArgument>& arguments);
    bool bindBlank(const GenericParam* param, GenericArgument value, const GenericItem& item, std::vector<GenericArgument>& arguments);
    // The type `extension` adds to when that's `type` or a class above it, with what fills in its blanks; else null.
    const Type* extendedType(const GenericExtension& extension, const Type* type, std::vector<GenericArgument>& arguments);
    // A send's arguments. `types` has those checked already, to fill in blanks; without `nodes` it has them all.
    struct SendArguments {
        const std::vector<Node*>* nodes = nullptr;
        std::vector<const Type*> types;
        SourceRange at;
    };
    // An extension whose `requires` isn't met, or is wrong, and the message arguments filled in the blanks of.
    struct FilledExtension {
        const GenericCopy* unfit = nullptr;
        MessageInfo* message = nullptr;
    };
    // Makes the generic extensions that give `type` this message. Without arguments, only those the type is enough for.
    FilledExtension fillInExtensions(const Type* type, const std::string& selector, const Node* use, SendArguments* given = nullptr);
    // Fills in the blanks the receiver doesn't, checking as many arguments as that takes. False when it can't, which is reported.
    bool inferBlanks(const GenericExtension& extension, const std::string& selector, const Node* use, SendArguments& given, std::vector<GenericArgument>& arguments);
    bool matchArgument(const Node* pattern, const Type* type, const GenericItem& item, std::vector<GenericArgument>& arguments);
    bool isFilledIn(const Node* pattern, const GenericItem& item, const std::vector<GenericArgument>& arguments);
    // The type `pattern` is with these blanks filled in, before there's a copy.
    const Type* typeWith(const Node* pattern, const GenericItem& item, const std::vector<GenericArgument>& arguments, const Node* use);
    std::string patternText(const Node* pattern, const GenericItem& item) const;
    // `{ … }`, or the block in `{ … } context: […]`; else null.
    static const BlockLiteral* blockLiteralIn(const Node* node);
    const GenericCopy* copyExtension(const Node* use, const GenericExtension& extension, const std::vector<GenericArgument>& arguments,
                                     const Type* extended, const std::string& selector, CopyFor purpose);
    void checkExtensionClashes();
    std::vector<std::string> identities(const std::vector<GenericArgument>& arguments) const;
    const GenericCopy* knownCopy(const Node* pattern, const std::vector<GenericArgument>& arguments) const;
    // Inside a copy, the bare name of a type of the same block: it has the same blanks.
    const GenericType* sameBlock(const std::string& name) const;
    // What `name` is before `of:`: the generic type, inside its own block too. Null when it's something else.
    const GenericType* genericNamed(const std::string& name, SourceRange range = {});
    // Whether `node` is just the name of one of the copy's blanks.
    bool namesBlank(const Node* node) const;
    // `use`, or if that's in a copy, the unit's own that led to it.
    const Node* unitUse(const Node* use) const;
    void reportTooManyCopies(const Node* use, const Node* pattern, const std::string& name);
    // `requires`, and checking each block once on its own (analyzerRequirements.cpp).
    struct RequiredMessage {
        const MessageDecl* decl = nullptr;
        std::vector<const Type*> params;
        const Type* result = nullptr;
    };
    // GN9: a blank's name isn't a type's, and nothing in the block is declared with it.
    bool checkBlankNames(const GenericDecl* block);
    bool checkRequires(const GenericDecl* block);
    bool checkRequiredClass(const GenericDecl* block, const RequiresDecl* requirement);
    // `requires M: View { … }`: while its block is checked, `M` is a class of its own that inherits `View`.
    const Type* addBlankClass(const std::string& name, uint64_t number);
    void resolveBlankClasses();
    void completeBlankClasses();
    void checkBlocks();
    void muteOutsideBlocks();
    bool isChecked(const Origin& origin) const;
    void copyBlocks(const std::vector<UnitItem>& items);
    void copyRequirements(GenericCopy* copy);
    const Type* filledIn(const GenericCopy* copy, const std::string& param);
    // What `requires` doesn't list yet for the blank to be a key (GN10); empty if it can be one.
    std::vector<std::string> missingForKey(const GenericDecl* block, const std::string& param);
    std::string whyNotKey(const Type* type);
    bool fitsEnumSet(const Node* site, const Type* element);
    RequiredMessage readRequirement(const MessageDecl* decl);
    void readRequirements();
    bool baseHas(const ClassInfo* base, const RequiredMessage& required);
    // Its types have errors, reported in the block.
    bool isWrong(const RequiredMessage& required) const;
    void finishBlockCheck();
    const Type* blankWithoutDefault(const Type* type) const;
    // `'T' can be any type`, `'M' can be any class that inherits 'View'`.
    static std::string blankCanBe(const Type* blank);
    static std::string blankHasNoDefault(const Type* blank);
    // In code made by filling in blanks: what's always or never true for this type may not be for the block.
    bool isInFilledCopy() const { return lookupCopy_ != nullptr && !lookupCopy_->isOwn; }
    const Type* checkBlankSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments, SourceRange selectorRange);
    void checkFits();
    std::string whyUnfit(const GenericCopy* copy);
    std::string whyNotUnderstood(const Type* type, const RequiredMessage& required);
    const FieldInfo* requiredField(const Type* type, const std::string& selector) const;
    // `Vector` without `of:`.
    void reportBareGeneric(const Node* name, const GenericType& generic);
    // `(Box of: string)`, where `Box` is a type: settles KeywordSend::isType.
    bool isTypeMessage(const Node* node);
    const Type* checkTypeMessage(const KeywordSend* send);
    // `Box of: string v: "x"`, without the parentheses.
    bool isBareGenericSend(const KeywordSend* send);
    // Whether a class around the node, or one it inherits, has the field; for before bodies are checked.
    bool isFieldName(const Node* node, const std::string& name);
    // A type's name, or a type message in parentheses.
    bool namesType(const Node* node);
    // Around the type of `Box of: string v: "x"`; none if it can't tell where that ends.
    std::vector<FixIt> parenthesize(const KeywordSend* send);
    // A declaration of `name` already in the unit and namespace being declared (imports don't count).
    bool declaredHere(const std::string& name) const;
    Origin currentOrigin() const { return Origin{unitModule_, unitModule_ == nullptr && exporting_, space_, lookupCopy_}; }

    // Names (design §11.5a): what a plain or dotted name means where the code is.
    struct Declaration {
        RecordInfo* record = nullptr;
        ClassInfo* classInfo = nullptr;
        EnumInfo* enumInfo = nullptr;
        NamedTypeInfo* named = nullptr;
        ConstantInfo* constant = nullptr;
        const GenericType* generic = nullptr;
        ThreadLocalInfo* threadLocal = nullptr;
        const ExecutorInfo* executor = nullptr;
        const Origin* origin = nullptr;
        bool isType() const { return origin != nullptr && constant == nullptr && threadLocal == nullptr && executor == nullptr; }
        explicit operator bool() const { return origin != nullptr; }
    };
    // A namespace a dotted prefix or a `use` path names: a module (null: the unit) and a path in it.
    struct SpaceTarget {
        const ModuleInfo* module = nullptr;
        std::string space;
    };
    struct UseInfo {
        const Use* node = nullptr;
        SpaceTarget target;
        // Whose `use` line it is; null for the unit's.
        const ModuleInfo* module = nullptr;
    };
    // Reports an ambiguous name at `range` unless it's empty; null when nothing matches.
    Declaration lookupName(const std::string& name, SourceRange range);
    Declaration lookupName(const std::string& name) { return lookupName(name, SourceRange{}); }
    // Records first, then classes, enums and so on; those of one kind in the order they were declared.
    std::vector<Declaration> declarationsNamed(const std::string& name) const;
    void indexNames() const;
    const Type* declarationValue(const Declaration& declared, const Node* node);
    static const Node* declarationNode(const Declaration& declared);
    // An exported generic block's code is compiled in other modules, which don't see what this unit keeps to itself.
    void checkPrivateUse(SourceRange range, const Declaration& declared);
    void checkPrivateUse(SourceRange range, const MessageInfo* target);
    void reportPrivateUse(SourceRange range, const std::string& name);
    // Whether the code being looked up from can see `module`: a generic block sees those its own module does.
    bool seesModule(const ModuleInfo* module) const;
    const ModuleInfo* visibleModule(const std::string& name) const;
    // Records in `model_.nameDeclarations` what a name in the unit's own source means.
    void noteName(const Node* name, const Declaration& declared);
    // `a`, `a.b.c` written as an identifier or a chain of field accesses on one; else "".
    static std::string dottedName(const Node* node);
    std::optional<SpaceTarget> resolveSpacePath(const std::string& path) const;
    bool namespaceExists(const ModuleInfo* module, const std::string& space) const;
    void resolveUses(const Unit* unit);
    void checkUseNames();
    std::string qualifiedSpelling(const Declaration& declaration) const;
    // While code of a declaration is checked, names resolve from where it's declared.
    class LookupScope {
    public:
        LookupScope(Analyzer& analyzer, const Origin& origin)
            : analyzer_(analyzer), module_(analyzer.lookupModule_), space_(std::move(analyzer.space_)), copy_(analyzer.lookupCopy_)
        {
            analyzer.lookupCopy_ = origin.copy;
            analyzer.lookupModule_ = homeOf(origin);
            analyzer.space_ = origin.space;
            analyzer.muteOutsideBlocks();
        }
        ~LookupScope()
        {
            analyzer_.lookupCopy_ = copy_;
            analyzer_.lookupModule_ = module_;
            analyzer_.space_ = std::move(space_);
            analyzer_.muteOutsideBlocks();
        }
        LookupScope(const LookupScope&) = delete;
        LookupScope& operator=(const LookupScope&) = delete;

    private:
        Analyzer& analyzer_;
        const ModuleInfo* module_;
        std::string space_;
        const GenericCopy* copy_;
    };
    // Interface attributes on an imported message: @[keeps:], @[default].
    void applyInterfaceAttributes(MessageInfo* message, const MessageDecl* decl);
    void checkExports(const Unit* unit);
    bool importing() const { return unitModule_ != nullptr; }

    // reflection: `obj class`, `Button class`, `Class` messages (analyzerReflection.cpp)
    const Type* checkReflectionUnary(const UnarySend* send, const Type* receiver, const Type* expected);
    const Type* checkClassObjectKeyword(const KeywordSend* send, const Type* receiver, const Type* expected);
    const Type* checkGetField(const KeywordSend* send, const Type* expected);
    const Type* checkSetField(const KeywordSend* send);
    const Type* checkPerform(const KeywordSend* send, const Type* expected);
    const Type* checkClassNew(const UnarySend* send, const Type* expected);
    const Type* checkClassNamed(const KeywordSend* send);
    // An invoke-level operation (design §9): needs a Reflector on main; never in compile-time code.
    bool noteInvokeUse(const Node* site, const std::string& what);
    void checkReflector(const Unit* unit);
    // A literal class (`Button class`) as a reflection receiver, else null.
    const ClassInfo* staticClassOf(const Node* receiver) const;
    const Type* checkClassObjectBinary(const BinarySend* send);

    // compile-time code, constants, `meta`, `compiler` (analyzerCompileTime.cpp)
    void declareConstant(const Node* declaration);
    // @[threadLocal] variables (analyzerThreadLocals.cpp)
    void declareThreadLocal(const Node* declaration);
    void checkThreadLocal(ThreadLocalInfo* info);
    void settleThreadLocal(MessageInfo* maker);
    const Type* useThreadLocal(const Node* node, ThreadLocalInfo* info);
    void assignThreadLocal(const Assignment* assignment, const Type* type);
    bool namesThreadLocal(const Node* node) const;
    void declareUnitBlock(const StatementGroup* group);
    void checkConstant(ConstantInfo* constant);
    MessageInfo* compileTimeContext(const std::string& name);
    // Checks an item's code in its own context, where runtime variables aren't visible.
    const Type* checkCompileTimeItem(CompileTimeItem* item, const Type* expected);
    const Type* checkCompileTimeExpression(const AttributedExpr* expression, const Type* expected);
    void checkCompileTimeBlock(const StatementGroup* group);
    // A value that can be computed at compile time and embedded in the program.
    bool requireEmbeddable(const Node* node, const Type* type, const char* what);
    const Type* checkMeta(const UnarySend* send, const Type* receiver);
    const Type* checkMetaQuery(const UnarySend* send, const Type* metaType);
    // `b meta parameters`, `resultType`, `context`, `escapes`, `escapeReason`, `representation` (D18).
    const Type* checkBlockMeta(const UnarySend* send, const Type* subject);
    // The block literal a value surely is: a literal, `{ … } context: […]`, or a variable given
    // one of those once and never assigned again. Null when that isn't known.
    const BlockInfo* metaBlock(const Node* value, int depth = 0) const;
    // A block variable's values, for metaBlock; null for a value that isn't an expression.
    void noteBlockValue(const LocalInfo* local, const Node* value);
    // After checking: which block each per-block query asks about; after escape analysis, the answers.
    void resolveBlockMeta();
    void answerBlockMeta();
    const Type* checkCompilerSend(const KeywordSend* send);
    const ConstValue* makeConst(ConstValue value);
    ClassInfo* fieldMetaClass();
    ClassInfo* messageMetaClass();
    ClassInfo* synthesizeMetaClass(const char* name, const std::vector<std::pair<const char*, const Type*>>& fields);
    // Records what the current function calls, for ordering compile-time evaluation.
    void noteCall(const Node* site, const MessageInfo* target);
    void noteConstruct(const ClassInfo* info);

    // strings and containers (analyzerContainers.cpp)
    // Recorded on the `for` statement: the iterable may itself be a send (`s bytes`).
    const Type* checkCollectionIterable(const ForStmt* statement);
    const Type* checkStringUnary(const UnarySend* send, const Type* receiver);
    const Type* checkStringKeyword(const KeywordSend* send, const Type* receiver, const Type* expected);
    const Type* checkStringBinary(const BinarySend* send, const Type* left);
    const Type* checkInterpolatedString(const InterpolatedString* string);
    const Type* checkContainerUnary(const UnarySend* send, const Type* receiver);
    const Type* checkContainerKeyword(const KeywordSend* send, const Type* receiver, const Type* expected);
    // Gives a pending container its element (and key) type; false on a conflict.
    bool settleContainer(const Type* pending, const Type* key, const Type* element, const Node* site);
    // A pending container meets a concrete one (assignment, argument, return).
    bool unifyContainer(const Type* pending, const Type* concrete, const Node* site);
    // The element type a pending container now has, or null while unknown.
    const Type* elementOf(const Type* container, const Node* site, bool required);
    // Reports pending containers whose element type was never found.
    void finalizePendingContainers();
    void settleEnumSetSends();
    // A mutating send (`add:`, `at:put:`) needs its receiver to be a variable or field.
    void requireMutable(const Node* receiver, const std::string& selector);
    // Reports a change to a readable field from outside and, in a plain contract, to anything but a local.
    void checkChange(const Node* at, const Node* place, const std::string& selector);
    // A null place is never a local.
    void refuseContractChange(const Node* at, const Node* place, const std::string& selector);
    // The element type of a literal's elements: one type they all convert to, or a shared class or protocol.
    const Type* mergeElementTypes(const std::vector<const Type*>& types, const Node* site);

    // `owner` keys the variables declared in it (LocalInfo::scope): the statement list,
    // or the for loop, whose end releases them. Null keeps the enclosing scope's key.
    void pushScope(const void* owner = nullptr);
    // Variables declared from here on in the innermost scope get `owner` (a binding declared
    // before keeps its own key, such as a lock's value, which the scope mustn't release).
    void keyScope(const void* owner);
    void popScope()
    {
        scopes_.pop_back();
        scopeOwners_.pop_back();
    }
    LocalInfo* declareLocal(const std::string& name, const Type* type, const Node* decl, SourceRange nameRange);
    LocalInfo* lookupLocal(const std::string& name);
    const LocalInfo* rootLocal(const Node* node) const;
    // The start of a path of record fields and fixed-array elements: `a` in `(a at: i).p.x`.
    const Node* rootNode(const Node* node) const;
    // The path starts at a field of self's object, so its record fields can change in place.
    bool rootsAtObjectField(const Node* node) const;
    bool isTypeName(const std::string& name) const;

    // With orLeavesLoop, `break` and `continue` count too: an inlined `ifFailed { }` handler
    // ending in one never produces a value.
    bool alwaysReturns(const std::vector<Node*>& statements, bool orLeavesLoop = false) const;
    bool alwaysReturns(const Node* statement, bool orLeavesLoop = false) const;
    bool breaksOut(const Node* node, int depth) const;

    OverflowMode overflow() const { return overflow_.empty() ? OverflowMode::trap : overflow_.back(); }

    SemanticModel& model_;
    TypeTable& types_;
    DiagnosticEngine& diagnostics_;
    const Unit* unit_ = nullptr;
    FunctionContext context_;
    std::vector<std::unordered_map<std::string, LocalInfo*>> scopes_;
    std::vector<const void*> scopeOwners_;
    // Values that a subrange or a bit-field takes, for checkConstantTraps.
    std::unordered_map<const Node*, const Type*> subrangeConversions_;
    std::unordered_map<const Node*, const FieldInfo*> bitFieldValues_;
    std::vector<OverflowMode> overflow_;
    OverflowMode unitOverflow_ = OverflowMode::trap;
    // The unit header's `@[reflect: level]`, the default for its classes.
    ReflectLevel unitReflect_ = ReflectLevel::introspect;
    // The unit header's `@[noalloc]`, the default for its messages.
    bool unitNoalloc_ = false;
    // `@[noalloc]` / `@[allocates]` on a message, else `byDefault`; @[interrupt] implies it.
    void applyNoalloc(MessageInfo* message, const MessageDecl* decl, bool byDefault);
    // Overrides and protocol implementations of a @[noalloc] message are @[noalloc] too.
    void inheritNoalloc(ClassInfo* info);
    // Inside `unsafe` (a message, a `{ }` group or a parenthesised expression) when > 0.
    int unsafeDepth_ = 0;
    // Puts back the state of the code being checked, for checking other code in the middle of it.
    class CheckingApart {
    public:
        explicit CheckingApart(Analyzer& analyzer);
        ~CheckingApart();
        CheckingApart(const CheckingApart&) = delete;
        CheckingApart& operator=(const CheckingApart&) = delete;

    private:
        Analyzer& analyzer_;
        // A block inside an operand has its own operands.
        OperandChecks* operands_;
        FunctionContext context_;
        std::vector<std::unordered_map<std::string, LocalInfo*>> scopes_;
        std::vector<const void*> owners_;
        std::vector<OverflowMode> overflow_;
        int unsafe_;
    };
    // The field access an assignment writes (and, in `u.a.b := v`, each one under it): a
    // @[union]'s field may be written there without unsafe, since nothing is read.
    const Node* unionWriteTarget_ = nullptr;
    // Raw pointer operations need an unsafe region (design §6.5); false (with an error) outside one.
    bool requireUnsafe(const Node* site, const std::string& what, const char* why = "works with raw memory");
    // I/O port and `Cpu` messages (analyzerHardware.cpp); null when the send isn't one.
    const Type* checkPortUnary(const UnarySend* send, const Type* receiver, const Type* expected);
    const Type* checkPortKeyword(const KeywordSend* send, const Type* receiver);
    // Vector messages and operands (analyzerVectors.cpp); null when the send isn't one.
    const Type* checkVectorUnary(const UnarySend* send, const Type* receiver);
    const Type* checkVectorKeyword(const KeywordSend* send, const Type* receiver);
    // The vector type of a binary operation with a vector on either side, or error.
    const Type* vectorOperands(const Type* left, const Type* right, const char* what, const Node* site);
    const Type* checkCpuSend(const Node* send, const std::string& selector, const std::vector<const Node*>& arguments, SourceRange selectorRange);
    const Type* cpuidResultType();
    // `Target` (analyzerTarget.cpp); null when the send isn't to it.
    const Type* checkTargetSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments, SourceRange selectorRange);
    // What it answers: a whole number, a bool or an enum member. Null for a message it hasn't.
    std::optional<TypeConstant> targetAnswer(const std::string& selector);
    void reportUnknownTargetMessage(const std::string& selector, SourceRange range);
    // TargetOs, TargetArchitecture or TargetProfile, made on first use; null for another name.
    EnumInfo* targetEnum(const std::string& name);
    // Conditions decided when compiling (analyzerDecided.cpp). A whole number, a bool (0 or 1) or an enum member's ordinal.
    struct Decided {
        int64_t value = 0;
        // False when part of it still has to run: `f and false`.
        bool isConstant = true;
    };
    std::optional<Decided> decidedValue(const Node* node);
    std::optional<Decided> decidedConstant(const ConstantInfo* constant);
    // What a checked condition is, when that's known, and leaves it in the model.
    std::optional<bool> decideCondition(const Node* condition);
    // While `side` is checked: when it's unused, "not on this target" errors are held back in it.
    class UnusedSide {
    public:
        UnusedSide(Analyzer& analyzer, const Node* side, bool isUnused, const Node* decidedBy);
        ~UnusedSide();
        UnusedSide(const UnusedSide&) = delete;
        UnusedSide& operator=(const UnusedSide&) = delete;

    private:
        Analyzer& analyzer_;
        bool wasUnused_;
        const GenericCopy* copy_;
    };
    bool inUnusedSide() const;
    // Every "not on this target" error. False when it's held back; the code is then checked as if the target had it.
    bool reportNotOnTarget(SourceRange range, const char* code, const std::string& message);
    // `needs`: "" or what of the system it needs, "'s threads".
    bool requireSystem(SourceRange range, const std::string& what, const char* needs = "");
    void noteSystemType(const Node* name, const Declaration& declared);
    // A field of a built-in class that only Windows has: `apartment` of `ThreadOptions`.
    void refuseWindowsOnly(SourceRange range, const FieldInfo* field);
    std::unordered_map<const ConstantInfo*, std::optional<Decided>> decidedConstants_;
    int constantChain_ = 0;
    std::set<std::string> refusedTypes_;
    // Interrupt handlers (design §6.8, analyzerHardware.cpp).
    const Type* interruptFrameType();
    void applyInterrupt(MessageInfo* message, const MessageDecl* decl);
    const Type* checkInterruptEntry(const Node* send, const ClassInfo* info, const std::vector<Node*>& arguments, bool onObject);
    // Each handler, and what it calls, touches only its own object's @[atomic] and
    // @[spinLock] fields and never waits (allocation is analyzeEffects'); answers those reported.
    std::unordered_set<const MessageInfo*> checkInterruptHandlers();
    // Tasks and durations (design §10.4, analyzerTasks.cpp); null when the send isn't one.
    const Type* checkTaskUnary(const UnarySend* send, const Type* receiver);
    const Type* checkTaskKeyword(const KeywordSend* send, const Type* receiver, const Type* expected);
    // `wait:` and `wait:ifTimedOut:` with these arguments; nullptr for another selector.
    const Type* checkTaskWait(const KeywordSend* send, const Type* type, const std::string& selector, const std::vector<Node*>& arguments);
    // Why `type` can't cross into another task, or empty when it can (design §10.4 decision 5).
    std::string notShareable(const Type* type);
    void checkStartedBlock(const BlockLiteral* literal, const BlockInfo* info);
    // `{ … } start` and `group start: { … }`: the block must be a literal without
    // parameters; answers its Task type (or the error type).
    const Type* checkStartedLiteral(const Node* blockNode, const Type* blockType, const char* selector, const char* example);
    // `pool start: { … }`, `group start: { … }` and `group start: { … } on: pool`, recorded as `op`.
    void checkThreadOptions(const Node* argument, const std::string& selector);
    const Type* checkStartIn(const KeywordSend* send, const std::string& op, const char* example);
    // `Tasks run: { [group] … }` (stage 2): inlined; waits for the group's tasks on every exit.
    const Type* checkTasksRun(const KeywordSend* send, const Type* expected);
    // `@[async]` on a declaration (stage 3): checks where it may go and that what
    // crosses to the other thread is shareable.
    void applyAsync(MessageInfo* message, const MessageDecl* decl);
    // Executors (analyzerExecutors.cpp).
    void declareExecutor(const ast::ExpressionStmt* declaration);
    const Type* useExecutor(const Node* node, const ExecutorInfo* info);
    const ExecutorInfo* executorOf(const Node* declaration);
    void applyRunsOn(MessageInfo* message, const MessageDecl* decl);
    const Type* checkExecutorSend(const Node* send, const std::string& selector, const std::vector<Node*>& arguments, const Type* expected);
    void checkExecutors();
    void noteExecutorLoss(const Node* node, const Type* from, const Type* to);
    // Values of a `@[runsOn:]` class taken as a base class or protocol that doesn't say so, with that type.
    std::unordered_map<ast::NodeId, std::pair<const ClassInfo*, const Type*>> executorLosses_;
    // What a send of `target` answers: its result, or a Task of it when async.
    // `receiver` is what `Self` stands for in the target's result.
    const Type* sentType(const Node* site, const MessageInfo* target, const Type* receiver = nullptr);
    const Type* checkAsyncMark(const ast::AttributedExpr* mark, const Type* expected);
    // Sends written `async x foo`, while they're checked, and those found to be @[async].
    std::unordered_set<const Node*> asyncMarks_;
    std::unordered_set<const Node*> asyncMarksUsed_;
    // A send or mark may be checked more than once; each error about the mark is reported once.
    std::unordered_set<const Node*> asyncReported_;
    std::unordered_set<const Node*> oldValueReported_;
    std::unordered_map<const LocalInfo*, std::vector<const Node*>> blockValues_;
    // The case expression being checked: its CaseStmt, the type expected, and each arm's value type.
    struct CaseValue {
        const CaseStmt* statement = nullptr;
        const Type* expected = nullptr;
        std::vector<std::pair<const Node*, const Type*>> arms;
    };
    CaseValue* caseValue_ = nullptr;
    // The expression last checked as a statement, and as a block's value, so a migration
    // fix-it (sema.oldIfTrue) can tell an `if` statement from an `if` expression.
    const Node* statementExpression_ = nullptr;
    const Node* blockValueExpression_ = nullptr;
    // Sends whose value nothing uses, so one with no result has nothing to answer (D16).
    std::unordered_set<const Node*> unusedValues_;
    void noteUnused(const Node* expression);
    const Type* answerInstance(const Node* node, const Type* type);
    struct InlinedGuard {
        Analyzer& analyzer;
        InlinedGuard(Analyzer& owner, InlinedBlock block) : analyzer(owner) { analyzer.context_.inlinedBlocks.push_back(block); }
        ~InlinedGuard() { analyzer.context_.inlinedBlocks.pop_back(); }
    };
    std::unordered_set<const Node*> leavesFixed_;
    // An `ifNil:` fix-it renames the block's parameter, so it waits until the send is checked.
    struct PendingLeave {
        const Node* statement = nullptr;
        const KeywordSend* send = nullptr;
        std::string message;
    };
    std::vector<PendingLeave> pendingLeaves_;
    void reportReturnInNilBlock(const ReturnStmt* statement, const InlinedBlock& block);
    void reportJumpLeavesBlock(const Node* statement);
    void flushPendingLeaves(const KeywordSend* send);
    std::vector<FixIt> ifNilStatementFix(const KeywordSend* send);
    std::vector<FixIt> loopStatementFix(const KeywordSend* send);
    std::vector<FixIt> blockReturnFix(const BlockLiteral* block, const ExpressionStmt* last);
    const Type* checkOptionalOr(const KeywordSend* send, const Type* receiver);
    struct BlockMetaQuery {
        const UnarySend* send = nullptr;
        const Node* value = nullptr;
        ConstValue* answer = nullptr;
        const BlockInfo* block = nullptr;
    };
    std::vector<BlockMetaQuery> blockMetaQueries_;
    // Every expression that is a send's receiver: `async` in front of one would cover
    // the send too, so its fix-it adds parentheses (`(async p checked) wait`).
    std::unordered_set<const Node*> receivers_;
    // Names that stand for a type where they're written, such as a label of a `case` over error types.
    std::unordered_set<const Node*> typeNames_;
    // Each group parameter and the function it belongs to: `group start:` must be sent
    // there, not from inside another block that could outlive the group.
    std::unordered_map<const LocalInfo*, const BlockInfo*> taskGroupHomes_;
    // `@[shareable]` classes (stage 4, analyzerTasks.cpp).
    void resolveShareable(ClassInfo* info);
    void resolveExecutor(ClassInfo* info);
    // Public messages and public field types of a shareable class must be shareable.
    void checkShareableClass(ClassInfo* info);
    // The first field (inherited ones too) that a generated `copy` would share although
    // it isn't shareable, or null; and the error for `x copy` on such a class.
    const FieldInfo* unshareableField(const ClassInfo* info);
    void checkShareableCopy(SourceRange where, const ClassInfo* info);
    // @[atomic], @[mutex] and Semaphore (stage 6, analyzerLocks.cpp).
    void applyFieldLock(const FieldDecl* decl, const ClassInfo* info, FieldInfo& field);
    // A class whose every field is @[atomic] or @[mutex] is shareable; its subclasses must keep that.
    void resolveSynchronized(ClassInfo* info);
    // The field a bare name, `o.f` or accessor send refers to, or null.
    const FieldInfo* referencedField(const Node* node) const;
    // A @[mutex] field may only be named as the receiver of `use:` / `waitUntil:then:`.
    void checkMutexUse(const Node* site, const FieldInfo* field);
    // `hits := hits + 1` on an @[atomic] field reads and writes in two steps.
    void checkAtomicUpdate(const Node* value, const FieldInfo* field);
    const Type* checkLockKeyword(const KeywordSend* send, const Type* receiver, const Type* expected);
    const Type* checkLockUnary(const UnarySend* send, const Type* receiver);
    const Type* checkMutexSend(const KeywordSend* send, const FieldInfo* field, const Type* expected);
    const Type* checkAtomicSend(const KeywordSend* send, const FieldInfo* field);
    // @[deferred] messages and their work items (design §6.8 decision 8).
    void applyDeferred(MessageInfo* message, const MessageDecl* decl);
    const Type* deferredWorkType();
    void addDeferredWork(ClassInfo* info);
    // The receivers of `use:` / `waitUntil:then:` sends, where naming a mutex field is allowed.
    std::unordered_set<const Node*> mutexReceivers_;
    // Whether a send to `receiverNode` (of class `info`) runs inside the object's turn:
    // to self or super, from the class's own code (or an extensionsInside extension).
    bool insideShareable(const Node* receiverNode, const ClassInfo* info) const;
    // `(self refresh) wait` in a shareable class: the task is queued behind this message.
    void checkWaitOnOwnQueue(const Node* taskNode);
    bool isOwnQueueTask(const Node* taskNode) const;
    void checkOutsideFieldName(const Node* name, const FieldInfo* field);
    // Locals holding a Task from an @[async] send to self, for checkWaitOnOwnQueue.
    std::unordered_set<const LocalInfo*> ownQueueTasks_;
    // Contracts (design §5.6 item 3, analyzerContracts.cpp).
    // `@[contracts: on|off]` on `node`; false when it isn't there (an error when its value is wrong).
    bool contractsSetting(const Node* node, bool& on);
    // Whether plain contracts in `message` are compiled: innermost setting, and --contracts=off.
    bool contractsOn(const MessageInfo* message);
    std::unordered_set<const Attribute*> reportedContracts_;
    void checkContractSection(MessageInfo* message, const ContractSection* section);
    void collectInheritedContracts(MessageInfo* message);
    void layOutContractFrame(MessageInfo* message, size_t first);
    const Type* checkContractCheck(const KeywordSend* send);
    const Type* contractFailureType();
    const Type* traceStepType();
    // Records a step of the error-return trace at `node` (design §5.6 item 4), when traces are on.
    void noteTraceSite(const Node* node, abi::TraceKind kind);
    // A plain `pre`/`post` must not change anything: assigning a field (or `fail`, `return`) there.
    bool inPlainContract() const { return context_.contractPart != 0 && !context_.inGuard; }
    // Error handling (design §5.6 item 4, analyzerFailures.cpp).
    void checkErrorSection(MessageInfo* message);
    // `@[fails: T]` (protocol messages; any message in an interface) and the interface's `@[abiFails: T]`.
    void applyFailsAttribute(MessageInfo* message, const MessageDecl* decl);
    const Type* failsAttributeType(const Attribute* attribute);
    // Integers, enums, records, strings and objects (named types, so interfaces can spell them).
    bool isErrorType(const Type* type) const;
    // What a send of `target` fails with: for a vtable send, any implementation below
    // the receiver's class may run.
    const Type* sendFailure(const Node* send, const MessageInfo* target);
    // Override families and protocol implementations share a calling convention (slotFailureType).
    void resolveFailureSlots();
    void checkFail(const FailStmt* statement);
    // Gives a bare `fail;` its value, the caught error; false when it has none to pass on.
    bool passOnCaught(const FailStmt* statement);
    void checkDefer(const DeferStmt* statement);
    void checkDeferBody(const DeferStmt* statement, const Type* errorType);
    // `defer ifFailed { [e] … }` is checked once its message's failure types are known
    // (after the body, or the section for one there), in the scopes it was written in.
    struct PendingDefer {
        const DeferStmt* defer;
        std::vector<std::unordered_map<std::string, LocalInfo*>> scopes;
        std::vector<const void*> owners;
        FunctionContext context;
        std::vector<OverflowMode> overflow;
        int unsafeDepth;
    };
    std::vector<PendingDefer> pendingDefers_;
    void resolvePendingDefers(const MessageInfo* message, bool inSection);
    // After a send of `target` is recorded: its failure goes to the enclosing
    // `ifFailed { }` (when `send` is the one being handled), the error section, or is an error.
    // An @[async] send doesn't fail: its Task carries the failure, to `wait`. Answers the send's type.
    const Type* noteFailingSend(const Node* send, const MessageInfo* target, const Type* result);
    // The same for a send that fails with `failure` without a target message (File's).
    void noteFailure(const Node* send, const std::string& selector, const Type* failure);
    const Type* checkFailureClause(const ast::KeywordSend* clause);
    void checkFailureHandler(const Node* failingSend, const Node* argument, const Type* failure, const Type* result);
    // `LargeInteger quad: 5`: a @[union] is created from one of its fields, the rest zero.
    const Type* checkUnionConstructor(const ast::KeywordSend* send, const RecordInfo* record, SourceRange selectorRange);
    // Adds `type` to what something fails with; false (with an error at `site`) on a second type.
    bool mergeFailure(const Type*& accumulated, const ast::Node*& accumulatedSite, const Type* type, const Node* site, const std::string& what);
    // Where a failing message can't be used yet, overrides that fail differently, and
    // sends that ran before their recursive target's failure was known.
    void checkFailingMessages();
    const Node* handledSend_ = nullptr;
    // The operand of `x = nil` / `x <> nil` or the receiver of `x ifNil:` …: read with its
    // declared type even where it's narrowed.
    const Node* unnarrowedRead_ = nullptr;
    // The receiver being read, and the message it's read for.
    const Node* readReceiver_ = nullptr;
    const std::string* readSelector_ = nullptr;
    // The subject of a `case` over error types, the only use of an error of several types.
    const Node* errorCaseSubject_ = nullptr;
    const Type* handledFailure_ = nullptr;
    struct RecursiveSend {
        const Node* send;
        const MessageInfo* target;
    };
    std::vector<RecursiveSend> recursiveSends_;
    struct ClassSend {
        SourceRange selectorRange;
        const ClassInfo* info = nullptr;
        const MessageInfo* target = nullptr;
        bool toValue = false;
    };
    std::vector<ClassSend> classSends_;
    // Sends already reported as unhandled: an operand can be checked twice (once for its type, once as a pair).
    std::unordered_set<ast::NodeId> unhandledReported_;
    // Console, Clock and File (design §10.3, analyzerIo.cpp); null when the send isn't one.
    // ensureIoType creates File, IoError or FileMode the first time `name` is used.
    void ensureIoType(const std::string& name, const Node* where);
    // Creates ThreadOptions, its enums or NativeThread when `name` is one of them, unless the unit declares it.
    void ensureThreadType(const std::string& name);
    void makeThreadOptions();
    void makeNativeThread();
    // `nativeHandle` and `duplicateNativeHandle` of a task, of `Thread current` and of a NativeThread;
    // null for any other send.
    const Type* checkNativeHandle(const UnarySend* send, const Type* receiver);
    // ensureIoType and ensureThreadType, plus the contract and trace types (ContractFailure, ContractPart, TraceStep, TraceKind) and the enums of `Target`, made on first mention.
    void ensureBuiltinType(const std::string& name, const Node* where);
    const Type* checkLibraryKeyword(const ast::KeywordSend* send, const Type* receiver);
    EnumInfo* builtinEnum(const char* name, const char* const* members, size_t count);
    const Type* checkIoUnary(const UnarySend* send, const Type* receiver);
    const Type* checkIoKeyword(const KeywordSend* send, const Type* receiver);
    bool checkIoBytes(const Node* argument, const char* selector, bool writable);
    const Type* checkFileKeyword(const KeywordSend* send, const Type* operand, const std::string& selector, const std::vector<Node*>& args);
    // Freestanding programs (design §6.4, analyzerHardware.cpp): `extends Platform`
    // hooks (implicitly @[noalloc]), their fixed signatures, and the entry export.
    void declarePlatformHooks(const ExtendsDecl* decl);
    void checkPlatformHookSignature(const MessageInfo* message);
    void checkFreestandingEntry(const Unit* unit);
    // Pointer and slice messages (analyzerPointers.cpp); null when the send isn't one.
    const Type* checkPointerUnary(const UnarySend* send, const Type* receiver, const Type* expected);
    const Type* checkPointerKeyword(const KeywordSend* send, const Type* receiver);
    const Type* checkAddress(const UnarySend* send, const Type* receiver);
    // `p.x` or `p.a.b`: the place is reached through a pointer, so its root needn't be a variable.
    bool reachesThroughPointer(const Node* node) const;
    // Only while resolving main's parameter types may `Reflector` appear.
    bool allowReflector_ = false;
    // The class whose class-side message's result is being resolved: `Self` stands for it.
    const ClassInfo* selfResult_ = nullptr;
    bool mainHasReflector_ = false;
    // The first send in this unit that acts through reflection (design §9).
    const Node* firstInvokeUse_ = nullptr;
    std::unordered_map<const MessageInfo*, int> checkState_;
    int blockCounter_ = 0;
    // The blocks of for-do loops being checked (design §5.5, D19).
    std::unordered_map<const BlockLiteral*, ForDoInfo*> forDoLiterals_;
    // Set by checkCollectionIterable when the subject has a `do:` the loop can run through.
    const Type* forDoSubject_ = nullptr;
    AnalyzeOptions options_;
    // The unit whose declarations are being collected: the compiled one, or an
    // imported module (then `unitModule_` is set).
    ModuleInfo* unitModule_ = nullptr;
    std::vector<PendingExtension> pendingExtensions_;
    std::vector<std::unique_ptr<GenericType>> generics_;
    // What declarationsNamed answers. The lists it's read from only grow, and a name in one doesn't
    // change, so each call adds what is new since the last.
    struct NameIndex {
        struct Entry {
            size_t list = 0;
            Declaration declaration;
        };
        std::unordered_map<std::string, std::vector<Entry>> entries;
        std::array<size_t, 8> read{};
    };
    mutable NameIndex nameIndex_;
    std::vector<std::unique_ptr<GenericExtension>> genericExtensions_;
    size_t coreExtensions_ = 0;   // the first of them, which bob's core declares
    std::unordered_map<std::string, std::vector<const GenericExtension*>> extensionsBySelector_;
    std::unordered_set<const GenericCopy*> reportedUnfit_;
    // typeWith's: they have no number, and aren't in the model.
    std::vector<std::unique_ptr<GenericCopy>> partCopies_;
    // The block type whose result is being inferred, while its block is checked.
    const Type* blockShape_ = nullptr;
    // How many of each imported module's generic blocks have been read.
    std::unordered_map<const ModuleInfo*, std::set<const GenericDecl*>> importedBlocks_;
    // Copies before this one have been through every phase before the checking of messages.
    size_t finishedCopies_ = 0;
    std::unordered_set<const ClassInfo*> lateClasses_;
    // The unit's `import` that is being read, directly or because another module needs it.
    const Import* currentImport_ = nullptr;
    size_t filledCopies_ = 0;
    // The typeIdentity of each type the unit extends for itself alone, with the message.
    std::set<std::pair<std::string, std::string>> privateExtensions_;
    std::unordered_map<const GenericParam*, const Type*> valueParams_;
    // The constants whose values are being folded, outermost first.
    std::vector<const ConstantInfo*> foldedConstants_;
    // By the `of:` type message's id: what it means, the error type included.
    std::unordered_map<ast::NodeId, const Type*> genericUses_;
    // By the class or `extends` in the block and the typeIdentity, or value, of what fills it in.
    std::map<std::pair<const Node*, std::vector<std::string>>, const GenericCopy*> copiesByTypes_;
    std::unordered_set<std::string> copyNames_;
    bool tooManyCopies_ = false;
    // This analysis is the one that checks the generic blocks.
    bool isBlockCheck_ = false;
    std::unordered_map<const Type*, std::vector<RequiredMessage>> blankMessages_;
    // The unit's and the blocks' own uses, and those of them whose types don't fit.
    struct UseToFit {
        const TypeMessage* use = nullptr;
        const GenericCopy* copy = nullptr;
        const GenericCopy* from = nullptr;   // the copy whose code has it, null for the unit's
    };
    std::vector<UseToFit> usesToFit_;
    std::vector<ast::NodeId> unfitUses_;
    // Filled in with something else than the class that a weak or unowned blank needs, and reported.
    std::unordered_set<const GenericCopy*> refusedCopies_;
    std::vector<std::unique_ptr<MessageInfo>> probes_;
    // The first error found by the checks of the whole unit.
    size_t firstUnitWide_ = 0;
    // While a copy's code is checked: its blanks come before other names.
    const GenericCopy* lookupCopy_ = nullptr;
    InterfaceCache ownCache_;   // for its node ids, without AnalyzeOptions::cache
    ProgramInfo* unitProgram_ = nullptr;
    bool exporting_ = false;
    // Where names are looked up from: a module (null: the compiled unit) and a namespace path.
    const ModuleInfo* lookupModule_ = nullptr;
    std::string space_;
    // Every namespace path (and each prefix of it) declared by each unit.
    std::set<std::pair<const ModuleInfo*, std::string>> namespaces_;
    std::vector<UseInfo> uses_;
};

}
