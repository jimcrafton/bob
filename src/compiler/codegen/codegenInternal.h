#pragma once

// The code generator's implementation class, shared by its source files
// (codeGenerator.cpp, codegenValues.cpp, codegenContainers.cpp).

#include "codegen/codeGenerator.h"
#include "codegen/debugInfo.h"
#include "codegen/natvis.h"

#include "abi.h"
#include "objectModel.h"
#include "ranges.h"

#include <llvm/ADT/MapVector.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>

#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bob::codegen::detail {

using namespace bob::ast;
using sema::OverflowMode;
using sema::SendKind;
using sema::Type;
using sema::TypeKind;

// How one value crosses the C ABI (design §6.6).
struct CPassing {
    enum class Kind : uint8_t {
        direct,    // in its own LLVM type
        coerced,   // a record whose bytes travel as `type`: an integer, or but for Windows also a few integers or reals, or a vector
        indirect,  // any other record: a pointer to a copy (for a result: a hidden sret pointer)
        onStack,   // Linux: the same, but the copy itself is the argument (byval)
    };
    Kind kind = Kind::direct;
    llvm::Type* type = nullptr;
};

// The registers Linux has left for a signature's next parameters.
struct CRegisters {
    int integers = 6;
    int reals = 8;
};

struct CSignature {
    llvm::FunctionType* type = nullptr;
    std::vector<CPassing> params;
    CPassing result;
    bool sret = false;
    std::vector<const sema::Type*> paramTypes;
    const sema::Type* resultType = nullptr;
    // A C variadic function: how many parameters are fixed (-1: all of them). The others
    // get C's default promotions (small integers and bool to int, real32 to double).
    int fixed = -1;
    // Linux and Apple's arm64: integers under 32 bits are widened by the caller, or for a result by the callee.
    bool widensIntegers = false;
};

// Stores of large aggregate values become memset/memcpy/memmove (codegenAggregates.cpp).
void lowerLargeAggregates(llvm::Module& module);

class Generator {
public:
    Generator(const sema::SemanticModel& model, llvm::LLVMContext& context, std::string dataLayout)
        : model_(model), context_(context), builder_(context, llvm::ConstantFolder(), llvm::IRBuilderCallbackInserter([this](llvm::Instruction* added) { noteInstruction(added); })),
          dataLayout_(std::move(dataLayout))
    {
    }

    // How the image shares the runtime (set before run).
    GenerateOptions shared_;

    std::unique_ptr<llvm::Module> run(const Unit* unit);

    // Evaluation mode: build the module that runs one compile-time item (see
    // generateEvaluationModule) instead of the program.
    void evaluate(const sema::CompileTimeItem* item, std::string thunk, std::string triple)
    {
        evaluating_ = item;
        thunkName_ = std::move(thunk);
        triple_ = std::move(triple);
    }
    uint64_t measure(const Type* type);

private:
    // ---- debug info (`-g`; codegenDebug.cpp) ----
    // Null without -g; then all of these do nothing. What the builder emits gets its current
    // location: the statement being compiled, or the closing brace while a scope is left.
    std::unique_ptr<DebugInfo> debug_;
    // Describes `function`, declared at `at`, under `name`. Its code has no line until something is located.
    // `body`: a block's first statement.
    void describeFunction(llvm::Function* function, const std::string& name, SourceRange at, bool artificial = false,
                          llvm::DISubroutineType* signature = nullptr, std::optional<SourceRange> body = std::nullopt);
    std::string debugName(const sema::MessageInfo* message) const;
    void locate(const Node* node);
    void locateEnd(const Node* node);
    // The closing brace of the statement list, when it has statements to find it by.
    void locateEnd(const std::vector<Node*>& statements);
    void locateAt(SourceRange at);
    // Code with no line of its own: it goes with the code before it.
    void locateNowhere();
    // A debugger stops at every address a line has, so a loop's header is one run of code: the
    // blocks that go round again are laid out here, before the body.
    void placeHere(std::initializer_list<const llvm::BasicBlock*> blocks);
    // The jump from the end of a loop's body: part of the last statement, or of the closing brace
    // when several ways through the body meet there.
    void leaveBody(llvm::BasicBlock* step, const std::vector<Node*>& body);
    // Puts the location back when it goes.
    struct KeepLocation {
        explicit KeepLocation(llvm::IRBuilderBase& builder) : builder(builder), saved(builder.getCurrentDebugLocation()) {}
        ~KeepLocation() { builder.SetCurrentDebugLocation(saved); }
        KeepLocation(const KeepLocation&) = delete;
        KeepLocation& operator=(const KeepLocation&) = delete;
        llvm::IRBuilderBase& builder;
        llvm::DebugLoc saved;
    };
    void noteInstruction(llvm::Instruction* added);
    // The scope being compiled: the innermost open one with variables of its own, else the function.
    llvm::DIScope* debugScope() const;
    // Entering (after openScope) and leaving a scope: its variables are visible only in its code.
    void openDebugScope();
    void closeDebugScope(llvm::DIScope* closed);
    // For code that's emitted once for each way it's reached, as a `defer`'s: a scope of its own in DWARF, as lldb sets a
    // breakpoint on a line once for each scope. True when it opened one, for closeScope to close.
    bool openCopyScope(const Node* node);
    // Tells the debugger where `local` lives, visible in the current scope.
    void describeLocal(const sema::LocalInfo* local);
    // Debuggers read a variable at a fixed place in the frame, or a reference there. A variable in a box, in a block's
    // environment or in a contract's frame gets a stack slot with its address (unoptimized only).
    void pointDebugSlot(const sema::LocalInfo* local);
    llvm::DISubroutineType* debugSignature(const Type* result, const std::vector<const Type*>& params, bool firstByAddress = false);
    // codegenDebugTypes.cpp. Offsets and sizes are those of the LLVM types bobc generates.
    llvm::DIType* debugType(const Type* type);
    llvm::DIType* makeDebugType(const Type* type);
    llvm::DIType* debugPointer(llvm::DIType* pointee);
    llvm::DIType* debugWord(const std::string& name);
    llvm::DIType* debugHeader();
    llvm::DIType* debugClassInfo();
    llvm::DIType* debugStringBuffer();
    llvm::DIType* debugByte();
    llvm::DIType* debugNamed(const std::string& name, const std::string& cppName, uint64_t bits, unsigned encoding);
    llvm::DIType* debugInteger(uint32_t bits, bool isSigned);
    llvm::DIType* debugCount();
    llvm::DIType* debugObject(const Type* type);
    llvm::DIType* debugContainer(const Type* type);
    llvm::DIType* debugBitSet(const Type* type);
    llvm::DIType* debugClassOf(const Type* type);
    void describeClasses();
    struct DebugField {
        std::string name;
        llvm::DIType* type;
        uint64_t offset;   // in bytes
        uint64_t size;
        const ast::Node* decl = nullptr;
        const sema::FieldInfo* bits = nullptr;   // a bit-field
    };
    llvm::DICompositeType* debugStruct(const std::string& name, const std::string& id, uint64_t size, bool isUnion = false);
    void setDebugFields(llvm::DICompositeType*& type, const std::vector<DebugField>& fields, llvm::DIType* base = nullptr);
    llvm::DIType* debugArray(const Type* element, uint64_t count);
    llvm::DIType* debugEnum(const sema::EnumInfo* info, const std::string& name, uint32_t bits, bool isSigned);
    std::string debugTypeId(const sema::Origin& origin, const std::string& name) const;
    std::string debugQualified(const sema::Origin& origin, const ast::Node* decl, const std::string& name) const;
    std::string debugClassName(const sema::ClassInfo* info) const;
    std::string debugDeclaredName(const sema::Origin& origin, const ast::Node* decl, std::string name) const;
    std::string debugTypeName(const Type* type) const;
    std::string debugClassKey(const sema::ClassInfo* info) const;
    std::string debugFieldExpression(const DebugField& field, const Type* type) const;
    uint64_t debugSize(const Type* type);
    std::unordered_map<const Type*, llvm::DIType*> debugTypes_;
    // The unit is a module or a lib.
    bool debugsModule_ = false;
    llvm::DIType* debugObjectBase_ = nullptr;
    llvm::DIType* debugClassInfo_ = nullptr;
    llvm::DIType* debugStringBuffer_ = nullptr;
    Natvis natvis_;
    std::map<std::pair<llvm::Function*, const sema::LocalInfo*>, llvm::AllocaInst*> debugSlots_;

    llvm::Type* llvmType(const Type* type);
    llvm::StructType* structType(const sema::RecordInfo* record);
    // The LLVM element of record field `index` (`@[align:]` markers shift them).
    unsigned recordSlot(const sema::RecordInfo* record, size_t index);
    void declareMessage(const sema::MessageInfo* message);
    void emitMessage(const sema::MessageInfo* message);
    llvm::Function* coreFunction(const sema::MessageInfo* message);
    void emitCoreMessages();
    void emitEntryPoint();
    void beginFunction(llvm::Function* function, const sema::MessageInfo* message, const std::vector<sema::LocalInfo*>& locals);

    // classes and objects
    llvm::StructType* objectType(const sema::ClassInfo* info);
    llvm::StructType* classInfoType(size_t vtableSize);
    void mergeCopies(llvm::GlobalObject* global);
    llvm::Constant* classIdentity(const sema::ClassInfo* info);
    llvm::GlobalVariable* selectorGlobal(const std::string& selector);
    // Protocol dispatch through itables (docs/proposals.md §2).
    llvm::GlobalVariable* protocolGlobal(const sema::ClassInfo* protocol);
    llvm::Function* witnessFunction();
    std::pair<llvm::Constant*, uint32_t> emitConformances(const sema::ClassInfo* info);
    void declareClass(const sema::ClassInfo* info);
    void emitClass(const sema::ClassInfo* info);
    void emitCopy(const sema::MessageInfo* message);
    void emitFieldAccessor(const sema::MessageInfo* message);
    // Builds an object: on the heap, or in `place` (a stack slot) when given.
    bool inOtherDll(const sema::ClassInfo* info) const;
    bool inheritsFromDll(const sema::ClassInfo* info) const;
    // Has the image's entry set the superclass, and what's inherited from another DLL (BobClassLink).
    void linkSuperclass(const sema::ClassInfo* info);
    // Later versions of a bob DLL (semantics.md, "bob DLLs", "New versions").
    void dependOnLayout(const sema::ClassInfo* info, bool ofMessages);
    void emitDllDispatch();
    llvm::Function* dispatchFunction(const sema::ClassInfo* info, const sema::MessageInfo* message);
    llvm::FunctionType* calledType(const sema::MessageInfo* message);
    llvm::Value* slotOf(llvm::Value* cls, const sema::ClassInfo* info, const sema::MessageInfo* message);
    void forwardTo(llvm::Value* target, llvm::Function* function);
    llvm::Function* inheritedThunk(const sema::MessageInfo* message, const sema::ClassInfo* info);
    const sema::ClassInfo* dllClassWith(const sema::ClassInfo* info, const sema::MessageInfo* message) const;
    bool changesInDll(const sema::ClassInfo* info, const sema::MessageInfo* message) const;
    llvm::Constant* emitClassTable(const sema::ClassInfo* info);
    llvm::Value* classTableEntry(llvm::Value* cls, uint32_t slot, const char* name);
    llvm::Value* receivingClass(const Node* receiver, const sema::SendInfo& send);
    llvm::Value* emitConstruct(const KeywordSend* send, const sema::SendInfo& info, llvm::Value* place = nullptr);
    // Stack objects (design §4.3a): slots are made when a function starts, the
    // object is built at its declaration, and its fields are released when the
    // frame exits or the declaration runs again.
    void allocateStackObjects(const sema::MessageInfo* message, const sema::BlockInfo* block);
    llvm::Value* emitStackObject(const Node* statement, const sema::StackObject& object);
    void initializeObjectHeader(llvm::Value* object, const sema::ClassInfo* info);
    void destroyStackObjects();
    llvm::Value* fieldAddress(llvm::Value* object, const sema::FieldInfo* field);
    llvm::Value* selfValue();
    llvm::FunctionType* methodType(const sema::MessageInfo* message);
    llvm::Function* reflectionThunk(const sema::MessageInfo* message);

    // reference counting
    void retainValue(llvm::Value* value, const Type* type);
    void releaseValue(llvm::Value* value, const Type* type);
    // Functions of borrowed messages and blocks (SemanticModel::borrowedMessages): nothing
    // they run can drop a reference, so they hold every reference at +0, with no retain or release.
    std::unordered_set<llvm::Function*> borrowedFunctions_;
    bool borrowing() const { return borrowedFunctions_.count(function_) != 0; }
    // The receiver of a send that answers it (D16), evaluated once and kept for the answer:
    // its value, or where it is when the send changes it in place.
    struct HeldReceiver {
        llvm::Value* value = nullptr;
        llvm::Value* address = nullptr;
        const Type* type = nullptr;
        bool answered = false;
    };
    std::unordered_map<const Node*, HeldReceiver> heldReceivers_;
    llvm::Value* emitAnsweringSend(const Node* node, const sema::SendInfo& send);
    // The held receiver as the send's (owned) value, where the send has succeeded.
    llvm::Value* answerReceiver(const Node* node);
    llvm::Value* emitSendOrFail(const Node* node, const sema::SendInfo& send);
    struct Temporary {
        llvm::Value* value;
        const Type* type;
    };
    bool producesOwned(const Node* node) const;
    // Variables and fields whose container is read without a reference of its own, while they're emitted.
    std::unordered_set<const Node*> borrowedReads_;
    bool canBorrow(const Node* read) const;
    bool changesNothing(const Node* node) const;
    // The container a send reads, borrowed when `arguments` can't change where it's stored.
    llvm::Value* emitReadContainer(const Node* receiver, const Type* type, const std::vector<Node*>& arguments = {});
    // Loop variables without a reference of their own: the loop's keeps its container, and so
    // every element, as it was until the loop ends.
    std::unordered_set<const sema::LocalInfo*> borrowedLocals_;
    void releaseContainersOf(const Node* send, size_t mark);
    std::vector<Temporary> takeContainers(size_t mark);
    llvm::Value* emitOwnedAs(const Node* expression, const Type* target);
    void storeReference(llvm::Value* address, llvm::Value* owned, const Type* type);
    // Locals that only ever hold stack objects get no retain/release at all.
    bool isStackOnly(const sema::LocalInfo* local) const;
    bool isStackOnlyValue(const Node* expression) const;
    void storeLocal(const sema::LocalInfo* local, llvm::Value* owned);
    void addTemporary(llvm::Value* value, const Type* type);
    void flushTemporaries(size_t mark);
    void releaseLocals();
    // `runPost`: a normal return runs the message's compiled `post` first; a failure doesn't.
    void emitReturn(llvm::Value* value, bool runPost = true);

    // Variable scopes (docs/semantics.md, "Scope exit"): each open statement list or for
    // loop, innermost last, with the `defer`s reached in it so far. Leaving a scope runs
    // its defers in reverse, then releases its variables and destroys its stack objects.
    struct CodeScope {
        const void* key;
        std::vector<const ast::DeferStmt*> defers;
        // `-g`: the scope its variables are in, when it has some.
        llvm::DIScope* debug = nullptr;
    };
    // The error a failure exit leaves with, for `defer ifFailed { [e] … }` (owned by the exit).
    struct FailingExit {
        llvm::Value* value;
        const Type* type;
    };
    std::vector<CodeScope> scopes_;
    // The current function's variables in declaration order (scopes release them in reverse).
    std::vector<const sema::LocalInfo*> functionLocals_;
    const FailingExit* failingExit_ = nullptr;
    void openScope(const void* key);
    void closeScope();
    void cleanScope(size_t index, const FailingExit* failing);
    // Every exit: clean the scopes from the innermost down to `depth`, leaving the task
    // groups and locks opened in them on the way, innermost first.
    void leaveScopes(size_t depth, const FailingExit* failing);
    void emitDefer(const ast::DeferStmt* defer, const FailingExit* failing);
    void pushLoop(llvm::BasicBlock* breakTarget, llvm::BasicBlock* continueTarget);

    // LLVM 23's getTerminator() asserts a well-formed block instead of
    // returning null, so this works on both 22 and 23.
    bool blockTerminated() const
    {
        const llvm::BasicBlock* block = builder_.GetInsertBlock();
        return !block->empty() && block->back().isTerminator();
    }
    void ensureLiveBlock();
    void emitStatements(const std::vector<Node*>& statements);
    void emitStatement(const Node* statement);
    void emitGroup(const Node* group);
    void emitIf(const IfStmt* statement);
    void emitDecided(const Node* condition, const sema::SemanticModel::DecidedCondition& decided);
    void emitFor(const ForStmt* statement);
    // `for x in obj` through obj's `do:` (design §5.5, D19), and the body's block function.
    void emitForDo(const sema::ForDoInfo* forDo);
    void emitForDoBody(const sema::BlockInfo* info);
    // Leaves the current function with `owned` (or nothing): a plain return, or, in a
    // for-do body, through its result variable and a `false` answer.
    void emitLeave(llvm::Value* owned);
    const sema::ForDoInfo* forDoBlock_ = nullptr;
    void emitCountingLoop(const sema::LocalInfo* local, const Node* lowNode, const Node* highNode, const std::vector<Node*>& body);
    void emitCase(const CaseStmt* statement);
    llvm::Value* errorSupports(llvm::Value* tagMatches, llvm::StructType* layout, llvm::Value* slot, const sema::ClassInfo* wanted);
    void store(const sema::LocalInfo* local, llvm::Value* value);
    llvm::Value* addressOf(const sema::LocalInfo* local);
    llvm::AllocaInst* entryAlloca(llvm::Type* type, const std::string& name);

    // ---- closures (codegenClosures.cpp) ----
    // A block value is {function, environment}. The environment is null (nothing
    // captured) or an object: a stack record with the immortal flag for blocks
    // that don't outlive their frame, otherwise a reference-counted heap closure.
    llvm::StructType* blockValueType();
    llvm::FunctionType* blockFunctionType(const Type* blockType);
    llvm::Value* emitBlockLiteral(const BlockLiteral* literal);
    bool isHeapBlock(const sema::BlockInfo* info) const;
    // A heap closure holds read-only captures (parameters, self, loop variables)
    // by value; everything else is the address of the variable (inside its box,
    // for a boxed variable).
    bool capturedByValue(const sema::BlockInfo* info, const sema::LocalInfo* local) const;
    llvm::StructType* environmentType(const sema::BlockInfo* info);
    llvm::GlobalVariable* environmentClass(const sema::BlockInfo* info);
    // A runtime class with no messages: just a size and a destroy function.
    llvm::GlobalVariable* plainClass(const std::string& name, llvm::StructType* layout, llvm::Function* destroy);
    bool isBoxed(const sema::LocalInfo* local) const;
    llvm::GlobalVariable* boxClass(const sema::LocalInfo* local);
    // The box object holding the variable stored at `address`.
    llvm::Value* boxOf(llvm::Value* address);
    // Gives a boxed variable a new box; the frame lets go of the old one, which
    // closures made earlier still share.
    void allocateBox(const sema::LocalInfo* local);
    // Stack slots for a function's variables (a box pointer for boxed ones).
    void createSlots(const std::vector<sema::LocalInfo*>& locals);

    // Fields and variables by ownership. A weak or unowned one holds the pointer
    // with a weak count; reading it gives an owned (+1) strong reference.
    llvm::Value* loadHeld(llvm::Value* address, const Type* type, sema::Ownership ownership, const std::string& name);
    // Stores an owned value, letting go of the old one.
    void storeHeld(llvm::Value* address, llvm::Value* owned, const Type* type, sema::Ownership ownership);
    // Stores an owned value into memory that holds nothing yet (a new object's field).
    void initializeHeld(llvm::Value* address, llvm::Value* owned, const Type* type, sema::Ownership ownership);
    void dropHeld(llvm::Value* value, const Type* type, sema::Ownership ownership);
    void copyHeld(llvm::Value* value, const Type* type, sema::Ownership ownership);
    // The field an assignment target names (`x` inside the class, `p.x`), if any.
    const sema::FieldInfo* assignedField(const Node* target) const;
    llvm::Function* emitBlockFunction(const sema::BlockInfo* info);
    llvm::Value* emitInlinedBody(const BlockLiteral* literal, const Type* resultType);
    // D4: an inlined block is a function whose code stays in place; `return` stores its
    // (owned) value, leaves the block's scopes and groups, and goes to the block's end.
    struct InlinedExit {
        llvm::BasicBlock* exit = nullptr;
        llvm::AllocaInst* slot = nullptr;
        const Type* result = nullptr;
        size_t scopes = 0;
        size_t groups = 0;
        size_t temporaries = 0;
    };
    std::vector<InlinedExit> inlinedExits_;
    llvm::Value* emitInlinedBlock(const BlockLiteral* literal, const Type* resultType);
    llvm::Value* emitInlinedStatements(const std::vector<Node*>& statements, const Type* resultType);
    void emitInlinedLeave(llvm::Value* owned);
    // A loop send's block: the loop helpers run it as an inlined block (`return;` ends one run).
    std::unordered_set<const std::vector<Node*>*> inlinedLoopBodies_;
    void emitLoopBody(const std::vector<Node*>& body);
    llvm::Value* emitInvoke(const Node* receiver, const std::vector<Node*>& arguments, const Type* blockType);
    llvm::Value* emitIfExpression(const IfExpr* expression);
    llvm::Value* emitCaseExpression(const CaseExpr* expression);
    // A case entry's body and its else: statements, or for a case expression one arm's value.
    void emitCaseBody(const CaseStmt* statement, const std::vector<Node*>& statements);
    void emitCaseValue(const Node* arm);
    struct CaseValueSlot {
        const CaseStmt* statement = nullptr;
        const Type* type = nullptr;
        llvm::Value* slot = nullptr;
    };
    CaseValueSlot* caseValue_ = nullptr;
    llvm::Value* emitInlinedIfNil(const KeywordSend* send, const sema::SendInfo& info);
    llvm::Value* emitOptionalOr(const KeywordSend* send, const sema::SendInfo& info);
    void emitTimesRepeat(const KeywordSend* send, const Type* countType);

    llvm::Value* emit(const Node* expression);
    llvm::Value* emitAs(const Node* expression, const Type* target);
    llvm::Value* widen(llvm::Value* value, const Type* from, const Type* to);
    llvm::Value* emitAddress(const Node* expression);
    void emitSharedEntry();
    void emitMacosImageStart();
    void applyDllStorage(const Unit* unit);
    // `@[bits: n]` fields: the value from its unit, and the unit with a new value put in.
    llvm::Value* extractBits(llvm::Value* unit, const sema::FieldInfo* field);
    llvm::Value* insertBits(llvm::Value* unit, const sema::FieldInfo* field, llvm::Value* value);
    llvm::Value* emitSend(const Node* node, const sema::SendInfo& send);
    llvm::Value* emitLiteral(const Node* node);

    llvm::Value* arithmetic(char op, llvm::Value* a, llvm::Value* b, const Type* type, OverflowMode mode);
    llvm::Value* emitStep(const Node* node, const sema::SendInfo& send);
    llvm::Value* neighbour(llvm::Value* value, const Type* type, const sema::EnumInfo* info, bool next);
    llvm::Value* divide(char op, llvm::Value* a, llvm::Value* b, const Type* type, OverflowMode mode);
    llvm::Value* negate(llvm::Value* value, const Type* type, OverflowMode mode);
    llvm::Value* compare(const std::string& op, llvm::Value* a, llvm::Value* b, const Type* type);
    llvm::Value* convert(llvm::Value* value, const Type* from, const Type* to);
    llvm::Value* shift(bool left, llvm::Value* value, llvm::Value* amount, const Type* type, const Type* amountType, OverflowMode mode);
    llvm::Value* minValue(const Type* type);
    llvm::Value* maxValue(const Type* type);
    // `at`: what the trap is on, when that isn't the code being compiled.
    void trapIf(llvm::Value* condition, abi::TrapReason reason, const Node* at = nullptr);

    // ---- phase 5: values (codegenValues.cpp) ----
    llvm::Function* runtimeFunction(const char* name, llvm::Type* result, std::vector<llvm::Type*> params);
    llvm::Constant* defaultValue(const Type* type);
    uint64_t sizeOf(const Type* type);
    // Value conversions the analyzer allowed implicitly: T -> T?, checked
    // conversions into subranges. Everything else goes through widen().
    llvm::Value* coerce(llvm::Value* value, const Type* from, const Type* to);
    llvm::Value* narrowToSubrange(llvm::Value* value, const Type* from, const Type* to, bool checked);
    llvm::Value* convertValue(const Node* expression, llvm::Value* value, const Type* target);
    llvm::Value* optionalPresent(llvm::Value* value, const Type* type);
    llvm::Value* optionalValue(llvm::Value* value, const Type* type);
    llvm::Value* makeOptional(llvm::Value* present, llvm::Value* value, const Type* type);
    // A function `void (ptr element)` that retains or releases a value of `type` in memory.
    llvm::Function* elementCallback(const Type* type, bool retain);
    llvm::Constant* elementDescriptor(const Type* type);
    // Where the running thread's value of a @[threadLocal] variable is (codegenTasks.cpp).
    llvm::Value* threadLocalAddress(const sema::ThreadLocalInfo* variable);
    // The BobExecutor of an `@[executor]`, and what is sent to it (codegenTasks.cpp).
    llvm::Value* executorAddress(const sema::ExecutorInfo* executor);
    llvm::Value* executorMessageName(const sema::MessageInfo& message);
    void requireExecutor(const sema::ExecutorInfo* executor, const std::string& what);
    // `target`, once it's known to run on the executor's thread.
    llvm::Function* executorThunk(llvm::Function* target, const sema::ExecutorInfo* executor, const std::string& what);
    // What BobClass::destroy is for a `@[runsOn:]` class.
    llvm::Function* destroyOnExecutor(const sema::ClassInfo* info);
    llvm::Value* emitExecutorSend(const Node* node, const sema::SendInfo& send);
    // `i1 (ptr, ptr)`: a payload enum's `=`, same member and equal payloads.
    llvm::Function* payloadEnumEquals(const Type* type);
    // Tuples (design §3.6): the same three, element by element.
    llvm::Function* tupleEquals(const Type* type);
    llvm::Function* tupleHash(const Type* type);
    llvm::Function* tuplePrint(const Type* type);
    llvm::Value* emitTupleLiteral(const Node* node, const sema::SendInfo& send);
    void emitDestructuring(const Destructuring* statement);
    // Stores the elements of `tuple` (borrowed) into the pattern's locals.
    void bindPattern(const std::vector<Node*>& pattern, llvm::Value* tuple, const Type* type, bool declares);
    // `for [k, v] in …`: bound by emitCollectionLoop once the loop variable holds the element.
    const ForStmt* loopPattern_ = nullptr;
    // `string (ptr)`: a payload enum's printString, in source form.
    llvm::Function* payloadEnumPrint(const Type* type);
    llvm::Value* valuesEqual(llvm::Value* left, llvm::Value* right, const Type* type);
    // `i64 (ptr)`: a payload enum's hash, equal for values `=` finds equal.
    llvm::Function* payloadEnumHash(const Type* type);
    // An i64, equal for equal values but for most types not mixed or seeded yet: hashWord does that, and
    // combineHash as it adds an element or a payload.
    llvm::Value* valueHash(llvm::Value* value, const Type* type);
    llvm::Value* hashWord(llvm::Value* word);
    llvm::Value* combineHash(llvm::Value* hash, llvm::Value* value);
    llvm::Value* payloadEnumTag(llvm::Value* value);

    llvm::GlobalVariable* enumValues(const sema::EnumInfo* info);
    llvm::Function* enumFindFunction(const sema::EnumInfo* info);
    // Ordinal (i32) of a valid enum value; -1-free.
    llvm::Value* enumOrdinal(llvm::Value* value, const sema::EnumInfo* info);
    llvm::Value* enumMember(llvm::Value* ordinal, const sema::EnumInfo* info);
    llvm::Value* emitEnumSend(const Node* node, const sema::SendInfo& send);
    llvm::Value* emitBitSetSend(const Node* node, const sema::SendInfo& send);
    llvm::Value* bitOf(llvm::Value* member, const Type* setType);
    // Loop over ordinals low..high (i32, inclusive), binding each member to `local`.
    void emitOrdinalLoop(const sema::LocalInfo* local, const Type* elementType, llvm::Value* low, llvm::Value* high,
                         const std::vector<Node*>& body, llvm::Value* setMask);
    llvm::Value* emitOptionalCompare(const BinarySend* send, const sema::SendInfo& info);

    // ---- compile time (codegenCompileTime.cpp) ----
    void emitThunk();
    // A compile-time value as code: an LLVM constant where possible (strings and
    // arrays become immortal read-only objects), otherwise built at run time.
    llvm::Value* materialize(const sema::ConstValue* value, const Type* type);
    // A reference to a constant, in the type its use has (a bare-literal constant adapts).
    llvm::Value* constantValue(const Node* use, const sema::ConstantInfo* constant);
    llvm::Constant* constantOf(const sema::ConstValue& value, const Type* type);
    llvm::Constant* recordConstant(const sema::ConstValue& value, const Type* type, std::vector<std::pair<unsigned, size_t>>* deferred);
    llvm::Value* emitCompileTimeSend(const Node* node, const sema::SendInfo& send);
    bool isCompileTimeContext(const sema::MessageInfo* message) const;

    // ---- phase 5: strings and containers (codegenContainers.cpp) ----
    // A string value is { ptr word, i64 info } (objectModel.h's BobStr): up to 15
    // bytes inline (info's top bit set, its top byte 0x80 | count), else a heap
    // buffer and its count. Runtime string functions take its address.
    llvm::StructType* stringType();
    // A string value constant: inline, or an immortal buffer and its count.
    llvm::Constant* stringLiteral(const std::string& text);
    // An immortal BobString buffer, for the runtime's metadata (class names, selectors).
    llvm::Constant* heapStringLiteral(const std::string& text);
    // The value of a metadata BobString pointer (null: the empty string).
    llvm::Value* stringOfObject(llvm::Value* object);
    // The value in a stack slot, for a runtime call that takes `const BobStr*`.
    llvm::Value* stringRef(llvm::Value* string);
    // Calls a runtime function whose last parameter is the `BobStr* out` result.
    llvm::Value* callStringResult(const char* name, std::vector<llvm::Type*> params, std::vector<llvm::Value*> args);
    // Where a string's bytes are: inside its (spilled) value, or in its buffer.
    llvm::Value* stringBytesPointer(llvm::Value* string);
    // The address of the buffer a string holds, or null (inline or empty).
    llvm::Value* stringObject(llvm::Value* string);
    // An enum's member names, as string values indexed by ordinal.
    llvm::GlobalVariable* enumNameTable(const sema::EnumInfo* info);
    llvm::Value* printString(llvm::Value* value, const Type* type);
    llvm::Value* emitStringSend(const Node* node, const sema::SendInfo& send);
    // `a + b + c`: the operands of a chain of string concatenations, left to right.
    void collectConcatParts(const Node* node, std::vector<const Node*>& parts) const;
    // The parts (borrowed) in a stack array, for bobStringConcatN / bobStringAppend.
    llvm::Value* emitStringParts(const std::vector<const Node*>& parts, size_t first);
    // `"a \(x) b"`: each part converted as `printString` would, then one concatenation.
    llvm::Value* emitInterpolatedString(const InterpolatedString* string);
    // `s := s + …` on a string variable or field: append in place (bobStringAppend). False when the assignment isn't that shape.
    bool emitStringAppend(const Assignment* assignment);
    bool isSamePlace(const Node* a, const Node* b) const;
    // A string's byte count, from its value; byte `index` of the bytes at `bytes`.
    llvm::Value* stringCount(llvm::Value* string);
    llvm::Value* stringByte(llvm::Value* bytes, llvm::Value* index);
    // `obj class` and the `Class` messages (codegenReflection.cpp); null if not one.
    llvm::Value* emitReflectionSend(const Node* node, const sema::SendInfo& send);
    // Whether a class is, or conforms to, another: `supports:` and a `case` over classes.
    llvm::Value* classSupports(llvm::Value* cls, const sema::ClassInfo* wanted);
    // The class's BobClassMeta, or null below the `introspect` level.
    llvm::Constant* emitClassMeta(const sema::ClassInfo* info);
    // ---- C functions (codegenExtern.cpp) ----
    CPassing cPassing(const Type* type);
    CPassing cPassingArm64(const Type* type);
    CPassing cPassingSystemV(const Type* type, bool isVariadic, CRegisters& left);
    llvm::AllocaInst* cSlot(const Type* type, const CPassing& passing, const char* name);
    CSignature cSignature(const std::vector<const Type*>& params, const Type* result, int fixed = -1);
    llvm::Value* promoteVariadic(llvm::Value* value, const Type* type);
    void applyCAttributes(llvm::Function* function, const CSignature& signature);
    void applyCAttributes(llvm::CallInst* call, const CSignature& signature);
    llvm::Value* toC(llvm::Value* value, const Type* type, const CPassing& passing);
    llvm::Value* fromC(llvm::Value* value, const Type* type, const CPassing& passing);
    // Calls `callee` (a C function pointer) with bob values; returns a bob value or null.
    llvm::Value* emitCCall(llvm::Value* callee, const CSignature& signature, const std::vector<llvm::Value*>& args);
    // A function with the C signature that calls `target` (bob ABI; `withEnvironment`: a null block environment first).
    llvm::Function* emitCThunk(const std::string& name, llvm::GlobalValue::LinkageTypes linkage, const CSignature& signature,
                               llvm::Function* target, bool withEnvironment);
    // A definition named `name`, taking over any declaration of that name already in the module.
    llvm::Function* cDefinition(const std::string& name, llvm::FunctionType* type, llvm::GlobalValue::LinkageTypes linkage);
    llvm::Function* cDeclaration(const std::string& name, const CSignature& signature);
    void emitExternImport(const sema::MessageInfo* message);
    // An import's string argument as a NUL-terminated C string; records (pointer, buffer) to free.
    llvm::Value* cStringArgument(llvm::Value* value, const Type* type, bool utf16, std::vector<std::pair<llvm::Value*, llvm::Value*>>& temporaries);
    void emitExport(const sema::MessageInfo* message);
    llvm::Value* emitCFunctionBlock(const sema::BlockInfo* info);
    llvm::Value* emitCFunctionInvoke(const Node* node, const sema::SendInfo& send);

    // I/O port and `Cpu` sends (codegenHardware.cpp); null for those with no value.
    llvm::Value* emitHardwareSend(const Node* node, const sema::SendInfo& send);
    // A call to side-effecting inline asm (AT&T syntax) with LLVM constraints.
    llvm::Value* emitInlineAsm(llvm::Type* result, const char* text, const char* constraints, const std::vector<llvm::Value*>& args);
    // `@[interrupt]` handlers (design §6.8): the entry stub's function, declared on first use, and its body.
    llvm::Function* interruptStub(const sema::MessageInfo* handler);
    void emitInterruptStub(const sema::MessageInfo* handler);
    // A freestanding program's runtime hooks (design §6.4): the `extends Platform`
    // messages behind C entry points, or defaults for the ones it leaves out.
    void emitPlatformHooks();
    // Tasks and durations (codegenTasks.cpp, design §10.4).
    llvm::Value* emitTaskSend(const Node* node, const sema::SendInfo& send);
    llvm::Function* emitTaskThunk(const Type* blockType);
    llvm::Value* emitStartTask(llvm::Value* block, const Type* blockType, bool onNewThread, llvm::Value* pool = nullptr);
    // The same on a new thread, with a `ThreadOptions` object.
    llvm::Value* emitStartThreadWith(llvm::Value* block, const Type* blockType, llvm::Value* options);
    std::vector<llvm::Value*> startTaskArguments(llvm::Value* block, const Type* blockType);
    // `@[async]` messages: `<symbol>.start` takes the message's arguments, copies them
    // into an environment object and starts a task that calls the body with them.
    std::unordered_map<const sema::MessageInfo*, llvm::Function*> asyncStarts_;
    void emitAsyncStart(const sema::MessageInfo* message);
    // What a failing task keeps where a plain task keeps its result: { result, { i1 failed, E error } }
    // (no result field when there's none). The message's run thunk passes the inner slot.
    llvm::StructType* taskOutcomeType(const Type* result, const Type* failure);
    llvm::Value* emitTimedWait(const Node* node, const sema::SendInfo& send, llvm::Value* task, llvm::Value* done);
    llvm::Constant* taskOutcomeDescriptor(const Type* result, const Type* failure);
    // What a direct send calls: the body, or its `.start` wrapper when @[async].
    llvm::Function* callee(const sema::MessageInfo* message) const;
    llvm::Value* emitInstanceCall(const sema::SendInfo& send, llvm::Value* self, const std::vector<llvm::Value*>& args);
    // @[shareable] objects (design §10.4 decision 6).
    llvm::Value* turnOf(llvm::Value* object);
    llvm::Constant* turnName(const sema::ClassInfo* info, const std::string& selector);
    void enterTurn(llvm::Value* object, const sema::ClassInfo* info, const std::string& selector);
    void leaveTurn(llvm::Value* object);
    llvm::Function* turnTakingThunk(const sema::MessageInfo* message, const sema::ClassInfo* info);
    // Groups of the `Tasks run:` blocks being emitted in this function, innermost
    // last, with how many loops were open when each began: leaving the block by
    // `return`, `break` or `continue` waits for the groups it leaves.
    // The `use:` blocks of @[mutex] fields and Semaphores (codegenLocks.cpp) are kept in
    // the same list, so every exit leaves groups and locks innermost first.
    struct OpenGroup {
        enum class Kind { group, mutex, spinLock, semaphore, executor };
        const sema::LocalInfo* local;
        llvm::Value* group;
        // `Tasks run: { … } on: pool`: the default for `group start:` (null: the default pool).
        llvm::Value* pool;
        size_t loops;
        Kind kind = Kind::group;
        // mutex: `group` is the object (retained while held), `lock` its BobMutex and
        // `value` the field's value, moved into `local`; semaphore: `lock` is the
        // Semaphore (retained while held).
        llvm::Value* lock = nullptr;
        llvm::Value* value = nullptr;
        const Type* valueType = nullptr;
        // spinLock: the slot holding the flags to restore (whether interrupts were on).
        llvm::Value* flags = nullptr;
        // How many scopes were open when it began: its body is scope `scopes`.
        size_t scopes = 0;
    };
    std::vector<OpenGroup> groups_;
    void pushGroup(OpenGroup open);
    void leaveGroup(const OpenGroup& open);
    // ---- @[atomic], @[mutex] and Semaphore (codegenLocks.cpp) ----
    llvm::Value* emitLockSend(const Node* node, const sema::SendInfo& send);
    llvm::GlobalVariable* interruptSlot(const sema::MessageInfo* handler);
    void leaveLockScope(const OpenGroup& open);
    // The object holding the field a lock send's receiver names (self for a bare name).
    llvm::Value* lockedObject(const Node* receiver);
    llvm::Value* mutexAddress(llvm::Value* object, const sema::FieldInfo* field);
    llvm::Value* atomicLoad(llvm::Value* address, const Type* type);
    void atomicStore(llvm::Value* value, llvm::Value* address);
    // How a field is stored in its object: a @[mutex] one is { BobMutex, value }.
    llvm::Type* fieldStorageType(const sema::FieldInfo& field);
    // ---- error handling (codegenFailures.cpp, design §5.6 item 4) ----
    // A failing message takes a hidden last parameter: the caller's slot, { i1 failed, E error }.
    // The caller clears `failed` before the call and tests it after.
    llvm::StructType* failureSlotType(const Type* errorType);
    // Adds a fresh slot for `target` when it fails; remembered as lastFailureSlot_.
    void appendFailureSlot(const sema::MessageInfo* target, std::vector<llvm::Value*>& args);
    llvm::Value* emitFailingSend(const Node* node, const sema::SendInfo& send, const sema::Failure& failure);
    // A send whose failure comes from somewhere other than a slot (the runtime, a task): when
    // `failed`, `error()` (owned) goes to the send's handler or the error section, and the trace
    // starts at the send, named `failsIn`; otherwise `success()` is the result.
    llvm::Value* emitOutcome(const Node* node, const sema::SendInfo& send, llvm::Value* failed, const std::function<llvm::Value*()>& error,
                             const std::function<llvm::Value*()>& success, const std::string& failsIn);
    void emitFail(const FailStmt* statement);
    // Error-return traces: a step at `node` as sema recorded it (`kind` < 0) or with `kind`,
    // when the unit records traces. The step is a constant laid out as the TraceStep record.
    void recordTrace(const Node* node, int32_t kind = -1, const std::string& message = {});
    llvm::Value* emitTraceSteps();
    std::map<std::pair<ast::NodeId, int32_t>, llvm::Constant*> traceSites_;
    // Its own post or an inherited one (a protocol's, an overridden message's) is compiled.
    bool runsPost(const sema::MessageInfo* message);
    // Leaves the body for the error section with `owned` (the error): what `return` releases, then a branch.
    void enterErrorSection(llvm::Value* owned, const Type* type);
    // What an error of `type` is held as when it reaches the section (one of its types).
    const Type* sectionTypeFor(const Type* type) const;
    void emitErrorSection(const sema::MessageInfo* message);
    // ---- contracts (codegenFailures.cpp, design §5.6 item 3) ----
    // pre runs at entry; returns store the result and branch to the post block, which
    // checks and then really returns.
    void emitPre(const sema::MessageInfo* message);
    void emitPost(const sema::MessageInfo* message);
    // A @[shareable] class's message checking an inherited contract: its turn is marked so
    // the contract's sends to self (through the protocol, which takes the turn) run nested.
    // Every return while it's marked unmarks it first (emitReturn).
    void beginContractTurn();
    void endContractTurn();
    llvm::Value* contractTurn_ = nullptr;
    llvm::Value* emitContractCheck(const KeywordSend* send);
    // Vector messages (codegenVectors.cpp).
    llvm::Value* emitVectorOperation(const Node* node, const sema::SendInfo& send);
    llvm::Value* reciprocalSqrtEstimate(llvm::Value* value, const Type* type);
    llvm::BasicBlock* postBlock_ = nullptr;
    llvm::AllocaInst* resultSlot_ = nullptr;
    llvm::Value* failureSlot_ = nullptr;
    llvm::BasicBlock* errorBlock_ = nullptr;
    llvm::Value* lastFailureSlot_ = nullptr;
    // ---- contracts other modules run (codegenContracts.cpp, design §5.6 item 3 decision 6) ----
    // `<symbol>.pre` (part 0) and `.post` (1): i32 (self, params..., frame, [result,] failure, result out),
    // answering a ContractStatus; `.drop` (2): void (frame) releases pre's locals.
    enum class ContractStatus : uint32_t { proceed = 0, returned = 1, failed = 2 };
    llvm::Function* contractFunction(const sema::MessageInfo* message, int part);
    void emitExportedContracts();
    void emitContractFunction(const sema::MessageInfo* message, bool isPost);
    void emitContractDrop(const sema::MessageInfo* message);
    // In a contract function: leaves it with `status`, a guard's `return` value put in the result out.
    void emitContractExit(ContractStatus status, llvm::Value* value);
    // In a message running an imported contract: the frame, then calling a part and acting on its status.
    void openImportedContract(const sema::MessageInfo* contract);
    void runImportedContract(const sema::MessageInfo* contract, bool isPost);
    std::map<std::pair<const sema::MessageInfo*, int>, llvm::Function*> contractFunctions_;
    bool inContractFunction_ = false;
    llvm::Value* contractResult_ = nullptr;
    std::unordered_set<const sema::LocalInfo*> frameLocals_;
    std::vector<std::pair<const sema::MessageInfo*, llvm::Value*>> contractFrames_;
    // Console, Clock and File sends (codegenIo.cpp, design §10.3).
    llvm::Value* emitIoSend(const Node* node, const sema::SendInfo& send);
    llvm::Value* emitIoOutcome(const Node* node, const sema::SendInfo& send, llvm::Value* errorSlot,
                               const std::function<llvm::Value*()>& success);
    // The address and count of a string, byte array, fixed array or slice argument.
    std::pair<llvm::Value*, llvm::Value*> ioBytes(const Node* argument, bool writable);
    // Pointer and slice sends (codegenPointers.cpp); null if not one.
    llvm::Value* emitPointerSend(const Node* node, const sema::SendInfo& send);
    // Whether a field place (`p.x`, `r.a.b`) is reached through a volatilePointer; `align` is its alignment.
    bool placeAccess(const Node* place, llvm::Align& align) const;
    bool throughPointer(const Node* place) const;
    // What a @[mutating] send changes. A bit-field, or a volatile or unaligned field, is changed
    // in a copy (`address`) that closePlace stores back at `home`.
    struct ChangedPlace {
        llvm::Value* address = nullptr;
        llvm::Value* home = nullptr;
        const Node* node = nullptr;
        // `p position moveBy: 3`: what `position` was sent to, already evaluated. The value is in
        // `address` between beginChange and endChange, which sends the setter.
        const ast::UnarySend* accessor = nullptr;
        std::shared_ptr<ChangedPlace> holder;
    };
    // Works out where the receiver is (before the send's arguments), makes `address` ready
    // (after them), and stores what has no address of its own back.
    ChangedPlace openPlace(const Node* receiver);
    void beginChange(ChangedPlace& place);
    void endChange(ChangedPlace& place, const Node* receiver);
    // The same for a container, which is changed where it is even in packed or volatile memory.
    ChangedPlace openContainer(const Node* receiver);
    llvm::Function* fieldOffsetFunction();
    llvm::Value* emitContainerSend(const Node* node, const sema::SendInfo& send);
    llvm::Value* emitArrayLiteral(const ArrayLiteral* literal, const sema::SendInfo& send);
    // The address of a container variable/field for a mutating send; null if none.
    llvm::Value* arrayCount(llvm::Value* array);
    llvm::Value* arrayElementAddress(llvm::Value* array, llvm::Value* index, const Type* element);
    void noteStringCount(llvm::CallInst* call);
    llvm::MDNode* memoryTag(const char* kind);
    void noteArrayRead(llvm::Value* array);
    void noteElementAccess(llvm::Value* access, const Type* element);
    llvm::Value* uniqueArrayData(llvm::Value* address, llvm::Value* array, const Type* element);
    llvm::Value* emitCompared(const Node* node, const Node* next, const Type* type);
    llvm::Value* checkedIndex(llvm::Value* index, const Type* indexType, llvm::Value* count);
    llvm::Value* fixedIndex(llvm::Value* index, const Type* fixedType);
    llvm::Value* spill(llvm::Value* value, const std::string& name);
    // Visits a collection, binding each element (or key and value) and running `body`.
    void emitCollectionLoop(const Node* collection, const Type* type, const std::vector<const sema::LocalInfo*>& locals,
                            const std::vector<Node*>& body, const std::string& selector);

    const sema::SemanticModel& model_;
    llvm::LLVMContext& context_;
    llvm::IRBuilder<llvm::ConstantFolder, llvm::IRBuilderCallbackInserter> builder_;
    std::string dataLayout_;
    std::unique_ptr<llvm::Module> module_;
    llvm::Function* trapFunction_ = nullptr;
    llvm::Function* retainFunction_ = nullptr;
    llvm::Function* releaseFunction_ = nullptr;
    llvm::Function* allocFunction_ = nullptr;
    llvm::Function* msgSendFunction_ = nullptr;

    std::vector<Temporary> temporaries_;
    std::unordered_map<const sema::ClassInfo*, llvm::StructType*> objectTypes_;
    std::unordered_map<const sema::ClassInfo*, llvm::GlobalVariable*> classGlobals_;
    std::unordered_map<const sema::ClassInfo*, llvm::Function*> initFunctions_;
    std::unordered_map<const sema::ClassInfo*, llvm::Function*> newFunctions_;
    std::unordered_map<const sema::ClassInfo*, llvm::Function*> initsFunctions_;
    std::unordered_map<const sema::ClassInfo*, llvm::Function*> destroyFunctions_;
    std::unordered_map<std::string, llvm::GlobalVariable*> selectors_;
    std::unordered_map<const sema::ClassInfo*, llvm::GlobalVariable*> protocolGlobals_;
    std::unordered_map<const sema::MessageInfo*, llvm::Function*> reflectionThunks_;
    std::set<std::pair<const sema::ClassInfo*, bool>> layoutsUsed_;
    std::unordered_map<std::string, llvm::GlobalVariable*> turnNames_;
    std::map<std::pair<const sema::MessageInfo*, const sema::ClassInfo*>, llvm::Function*> turnThunks_;
    llvm::Function* function_ = nullptr;
    const sema::MessageInfo* message_ = nullptr;
    const sema::BlockInfo* block_ = nullptr;
    llvm::Value* environment_ = nullptr;
    std::unordered_map<const sema::MessageInfo*, llvm::Function*> functions_;
    std::vector<const sema::MessageInfo*> coreMessages_;
    std::unordered_map<const sema::ThreadLocalInfo*, llvm::GlobalVariable*> threadLocals_;
    std::unordered_map<const sema::RecordInfo*, llvm::StructType*> structs_;
    std::unordered_map<const sema::RecordInfo*, std::vector<unsigned>> recordSlots_;
    // An alloca, or in an exported contract function a place in pre's frame.
    // In order of declaration, so releaseLocals can go in reverse.
    llvm::MapVector<const sema::LocalInfo*, llvm::Value*> slots_;
    struct StackSlot {
        llvm::AllocaInst* object;
        llvm::AllocaInst* built;
        const sema::LocalInfo* local;
        const sema::ClassInfo* classInfo;
    };
    std::unordered_map<ast::NodeId, StackSlot> stackSlots_;
    // The model's stack objects by the block or message they live in.
    std::unordered_map<const void*, std::vector<std::pair<ast::NodeId, const sema::StackObject*>>> stackObjectsOf_;
    std::unordered_map<const sema::BlockInfo*, llvm::StructType*> environmentTypes_;
    std::unordered_map<const sema::BlockInfo*, llvm::GlobalVariable*> environmentClasses_;
    std::unordered_map<const sema::LocalInfo*, llvm::GlobalVariable*> boxClasses_;

    std::unordered_map<const Type*, llvm::Function*> retainCallbacks_;
    std::unordered_map<const Type*, llvm::Function*> releaseCallbacks_;
    std::unordered_map<const Type*, llvm::Function*> equalsFunctions_;
    std::unordered_map<const Type*, llvm::Function*> printFunctions_;
    std::unordered_map<const Type*, llvm::Function*> hashFunctions_;
    std::unordered_map<const Type*, llvm::Constant*> descriptors_;
    std::unordered_map<const sema::EnumInfo*, llvm::GlobalVariable*> enumValueTables_;
    std::unordered_map<const sema::EnumInfo*, llvm::GlobalVariable*> enumNameTables_;
    std::unordered_map<const sema::EnumInfo*, llvm::Function*> enumFinders_;
    std::map<std::string, llvm::Constant*> stringLiterals_;
    llvm::StructType* stringType_ = nullptr;
    // Embedded arrays, one read-only object per compile-time value.
    std::map<const sema::ConstValue*, llvm::Constant*> constantArrays_;
    const sema::CompileTimeItem* evaluating_ = nullptr;
    std::string thunkName_;
    std::string triple_;
    // "#fingerprint" of the module or lib being compiled; empty for a program.
    std::string identitySuffix_;

    struct LoopTargets {
        llvm::BasicBlock* breakTarget;
        llvm::BasicBlock* continueTarget;
        size_t scopes;
    };
    std::vector<LoopTargets> loops_;
    // From trapIf; they move to the end of their functions, so that without optimization a check that passes
    // goes straight on instead of jumping over its trap.
    std::vector<llvm::BasicBlock*> trapBlocks_;
};

}
