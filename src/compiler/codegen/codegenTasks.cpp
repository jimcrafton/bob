// Tasks and durations (design §10.4). `{ … } start` emits a `run` thunk for the
// site and calls bobTaskStart; `wait` calls bobTaskWait and then copies the
// result out of the task (each wait answers its own reference).

#include "codegenInternal.h"

namespace bob::codegen::detail {

namespace {

int64_t durationFactor(const std::string& selector)
{
    if (selector == "microseconds") {
        return 1000;
    }
    if (selector == "milliseconds") {
        return 1000000;
    }
    if (selector == "seconds") {
        return 1000000000;
    }
    return 1;
}

}

llvm::StructType* Generator::taskOutcomeType(const Type* result, const Type* failure)
{
    std::vector<llvm::Type*> fields;
    if (sema::canonical(result)->kind != TypeKind::voidType) {
        fields.push_back(llvmType(result));
    }
    fields.push_back(failureSlotType(failure));
    return llvm::StructType::get(context_, fields);
}

// The runtime releases a finished task's result through this: the error when the
// task failed, the result otherwise (it's zero then).
llvm::Constant* Generator::taskOutcomeDescriptor(const Type* result, const Type* failure)
{
    llvm::Type* ptr = builder_.getPtrTy();
    result = sema::canonical(result);
    failure = sema::canonical(failure);
    bool hasResult = result->kind != TypeKind::voidType;
    bool releasesResult = hasResult && sema::needsCleanup(result);
    bool releasesError = sema::needsCleanup(failure);
    llvm::StructType* outcome = taskOutcomeType(result, failure);
    llvm::StructType* slot = failureSlotType(failure);
    unsigned slotIndex = hasResult ? 1 : 0;
    llvm::Constant* release = llvm::ConstantPointerNull::get(ptr);
    if (releasesResult || releasesError) {
        auto function = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false), llvm::GlobalValue::InternalLinkage,
                                               "task.outcome.release", module_.get());
        llvm::Function* savedFunction = function_;
        llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
        function_ = function;
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
        llvm::Value* area = function->getArg(0);
        llvm::Value* slotAddress = builder_.CreateStructGEP(outcome, area, slotIndex);
        llvm::Value* failed = builder_.CreateLoad(builder_.getInt1Ty(), builder_.CreateStructGEP(slot, slotAddress, 0));
        llvm::BasicBlock* errorBlock = llvm::BasicBlock::Create(context_, "error", function);
        llvm::BasicBlock* resultBlock = llvm::BasicBlock::Create(context_, "result", function);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "done", function);
        builder_.CreateCondBr(failed, errorBlock, resultBlock);
        builder_.SetInsertPoint(errorBlock);
        if (releasesError) {
            releaseValue(builder_.CreateLoad(llvmType(failure), builder_.CreateStructGEP(slot, slotAddress, 1)), failure);
        }
        builder_.CreateBr(done);
        builder_.SetInsertPoint(resultBlock);
        if (releasesResult) {
            releaseValue(builder_.CreateLoad(llvmType(result), builder_.CreateStructGEP(outcome, area, 0)), result);
        }
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
        builder_.CreateRetVoid();
        function_ = savedFunction;
        builder_.restoreIP(savedPoint);
        release = function;
    }
    llvm::StructType* layout = llvm::StructType::get(context_, {builder_.getInt64Ty(), ptr, ptr, builder_.getInt32Ty(), builder_.getInt32Ty()});
    uint64_t size = module_->getDataLayout().getTypeAllocSize(outcome);
    llvm::Constant* value = llvm::ConstantStruct::get(
        layout, {builder_.getInt64(size), llvm::ConstantPointerNull::get(ptr), release, builder_.getInt32(0), builder_.getInt32(0)});
    return new llvm::GlobalVariable(*module_, layout, true, llvm::GlobalValue::PrivateLinkage, value, "bob.taskOutcome");
}

// void run(task): call the block stored in the task and keep its result there.
llvm::Function* Generator::emitTaskThunk(const Type* blockType)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Function* thunk = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false), llvm::GlobalValue::InternalLinkage,
                                                   "task.run", module_.get());
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", thunk));
    llvm::Value* task = thunk->getArg(0);
    llvm::Value* function = builder_.CreateLoad(ptr, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskFunctionOffset));
    llvm::Value* environment = builder_.CreateLoad(ptr, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskEnvironmentOffset));
    llvm::Value* result = builder_.CreateCall(blockFunctionType(blockType), function, {environment});
    const Type* resultType = sema::canonical(blockType->result);
    if (resultType->kind != TypeKind::voidType) {
        builder_.CreateStore(result, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskResultOffset));
    }
    builder_.CreateRetVoid();
    builder_.restoreIP(savedPoint);
    return thunk;
}

llvm::Value* Generator::threadLocalAddress(const sema::ThreadLocalInfo* variable)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::GlobalVariable*& global = threadLocals_[variable];
    if (global == nullptr) {
        const std::string& name = variable->maker->symbolName;
        llvm::IRBuilderBase::InsertPointGuard guard(builder_);
        llvm::Function* make =
            llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false), llvm::GlobalValue::PrivateLinkage, name + ".make", module_.get());
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", make));
        builder_.SetCurrentDebugLocation(llvm::DebugLoc());
        builder_.CreateStore(builder_.CreateCall(functions_.at(variable->maker), {}), make->getArg(0));
        builder_.CreateRetVoid();
        llvm::StructType* layout = llvm::StructType::get(context_, {builder_.getInt32Ty(), builder_.getInt32Ty(), ptr, ptr});   // BobThreadLocal
        llvm::Constant* value = llvm::ConstantStruct::get(
            layout, {builder_.getInt32(0), builder_.getInt32(0), elementDescriptor(variable->field.type), make});
        global = new llvm::GlobalVariable(*module_, layout, false, llvm::GlobalValue::PrivateLinkage, value, name + ".variable");
    }
    return builder_.CreateCall(runtimeFunction("bobThreadLocalValue", ptr, {ptr}), {global}, variable->name);
}

// One program-wide, so a module's importers reach the module's own.
llvm::Value* Generator::executorAddress(const sema::ExecutorInfo* executor)
{
    if (llvm::GlobalVariable* known = module_->getNamedGlobal(executor->symbolName)) {
        return known;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::ArrayType* rest = llvm::ArrayType::get(builder_.getInt64Ty(), abi::executorSize / 8 - 1);
    llvm::StructType* layout = llvm::StructType::get(context_, {ptr, rest});   // BobExecutor
    llvm::Constant* value = nullptr;
    if (executor->origin.module == nullptr) {
        value = llvm::ConstantStruct::get(layout, {builder_.CreateGlobalString(executor->name, "executor.name", 0, module_.get()), llvm::Constant::getNullValue(rest)});
    }
    return new llvm::GlobalVariable(*module_, layout, false, llvm::GlobalValue::ExternalLinkage, value, executor->symbolName);
}

// Traps unless the running thread is in the executor's `run:`.
void Generator::requireExecutor(const sema::ExecutorInfo* executor, const std::string& what)
{
    llvm::Type* ptr = builder_.getPtrTy();
    builder_.CreateCall(runtimeFunction("bobExecutorRequire", builder_.getVoidTy(), {ptr, ptr}),
                        {executorAddress(executor), builder_.CreateGlobalString(what, "executor.needed")});
}

llvm::Function* Generator::executorThunk(llvm::Function* target, const sema::ExecutorInfo* executor, const std::string& what)
{
    const std::string name = target->getName().str() + ".on." + executor->name;
    if (llvm::Function* known = module_->getFunction(name)) {
        return known;
    }
    llvm::Function* thunk = llvm::Function::Create(target->getFunctionType(), llvm::GlobalValue::InternalLinkage, name, module_.get());
    llvm::IRBuilderBase::InsertPointGuard keep(builder_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", thunk));
    builder_.SetCurrentDebugLocation(llvm::DebugLoc());
    requireExecutor(executor, what);
    forwardTo(target, thunk);
    return thunk;
}

llvm::Function* Generator::destroyOnExecutor(const sema::ClassInfo* info)
{
    llvm::Function* destroy = destroyFunctions_.at(info);
    llvm::Function* function = llvm::Function::Create(destroy->getFunctionType(), llvm::GlobalValue::InternalLinkage,
                                                      destroy->getName().str() + ".on." + info->executor->name, module_.get());
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::IRBuilderBase::InsertPointGuard keep(builder_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    builder_.SetCurrentDebugLocation(llvm::DebugLoc());
    builder_.CreateCall(runtimeFunction("bobExecutorDestroy", builder_.getVoidTy(), {ptr, ptr, ptr}), {executorAddress(info->executor), function->getArg(0), destroy});
    builder_.CreateRetVoid();
    return function;
}

// What a trap calls the message: `Screen note:`.
llvm::Value* Generator::executorMessageName(const sema::MessageInfo& message)
{
    return builder_.CreateGlobalString((message.owner != nullptr ? message.owner->name + " " : std::string()) + message.selector, "executor.message");
}

llvm::Value* Generator::emitExecutorSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* none = builder_.getVoidTy();
    llvm::Value* executor = executorAddress(send.executor);
    if (send.op == "runPending") {
        return builder_.CreateCall(runtimeFunction("bobExecutorRunPending", builder_.getInt1Ty(), {ptr}), {executor});
    }
    if (send.op == "runUntilStopped" || send.op == "stop") {
        builder_.CreateCall(runtimeFunction(send.op == "stop" ? "bobExecutorStop" : "bobExecutorRunUntilStopped", none, {ptr}), {executor});
        return nullptr;
    }
    auto keyword = static_cast<const KeywordSend*>(node);
    if (send.op == "assume:") {
        requireExecutor(send.executor, "assume:");
        return emitInlinedBlock(static_cast<const BlockLiteral*>(keyword->arguments[0]), sema::canonical(send.resultType));
    }
    llvm::Value* wake = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    llvm::Value* environment = wake;
    size_t mark = temporaries_.size();
    if (keyword->arguments.size() == 2) {
        llvm::Value* block = emitAs(keyword->arguments[1], model_.typeOf(keyword->arguments[1]));
        wake = builder_.CreateExtractValue(block, {0});
        environment = builder_.CreateExtractValue(block, {1});
    }
    builder_.CreateCall(runtimeFunction("bobExecutorEnter", none, {ptr, ptr, ptr}), {executor, wake, environment});
    flushTemporaries(mark);
    pushGroup({nullptr, executor, nullptr, loops_.size(), OpenGroup::Kind::executor});
    mark = temporaries_.size();
    llvm::Value* value = emitInlinedBlock(static_cast<const BlockLiteral*>(keyword->arguments[0]), sema::canonical(send.resultType));
    flushTemporaries(mark);
    groups_.pop_back();
    if (!blockTerminated()) {
        builder_.CreateCall(runtimeFunction("bobExecutorLeave", none, {ptr}), {executor});
    }
    return value;
}

// Starts a task for a block value (borrowed) on `pool` (a TaskPool, borrowed), or
// the default pool when null: answers the task (+1).
std::vector<llvm::Value*> Generator::startTaskArguments(llvm::Value* block, const Type* blockType)
{
    llvm::Type* ptr = builder_.getPtrTy();
    const Type* resultType = sema::canonical(blockType->result);
    bool none = resultType->kind == TypeKind::voidType;
    uint64_t size = none ? 0 : static_cast<uint64_t>(module_->getDataLayout().getTypeAllocSize(llvmType(resultType)));
    llvm::Value* descriptor = none ? static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(ptr)) : elementDescriptor(resultType);
    return {emitTaskThunk(blockType), builder_.CreateExtractValue(block, {0}), builder_.CreateExtractValue(block, {1}), builder_.getInt64(size),
            descriptor};
}

llvm::Value* Generator::emitStartThreadWith(llvm::Value* block, const Type* blockType, llvm::Value* options)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::Type* i64 = builder_.getInt64Ty();
    auto field = [&](size_t index) {
        const sema::FieldInfo& info = model_.threadOptionsClass->fields[index];
        return builder_.CreateLoad(llvmType(info.type), fieldAddress(options, &info), info.name);
    };
    auto choice = [&](size_t index) {
        const Type* type = model_.threadOptionsClass->fields[index].type;
        llvm::Value* value = field(index);
        return builder_.CreateSelect(optionalPresent(value, type), optionalValue(value, type),
                                     llvm::ConstantInt::getSigned(i32, abi::threadOptionUnset));
    };
    std::vector<llvm::Value*> args = startTaskArguments(block, blockType);
    llvm::Value* processors = field(3);
    args.push_back(stringRef(field(0)));
    args.push_back(field(1));
    args.push_back(choice(2));
    args.push_back(builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), processors, abi::arrayDataOffset));
    args.push_back(arrayCount(processors));
    args.push_back(choice(4));
    return builder_.CreateCall(runtimeFunction("bobTaskStartThreadWith", ptr, {ptr, ptr, ptr, i64, ptr, ptr, i64, i32, ptr, i64, i32}), args);
}

llvm::Value* Generator::emitStartTask(llvm::Value* block, const Type* blockType, bool onNewThread, llvm::Value* pool)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    std::vector<llvm::Value*> args = startTaskArguments(block, blockType);
    if (pool != nullptr) {
        args.insert(args.begin(), pool);
        return builder_.CreateCall(runtimeFunction("bobTaskStartIn", ptr, {ptr, ptr, ptr, ptr, i64, ptr}), args);
    }
    llvm::Function* start = runtimeFunction(onNewThread ? "bobTaskStartThread" : "bobTaskStart", ptr, {ptr, ptr, ptr, i64, ptr});
    return builder_.CreateCall(start, args);
}

// The environment is an object { header, arguments… } holding its own reference
// to each argument; the task keeps it alive and its destroy lets them go.
void Generator::emitAsyncStart(const sema::MessageInfo* message)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::Function* body = functions_.at(message);
    llvm::Function* start = asyncStarts_.at(message);
    std::vector<const Type*> types;
    if (message->self != nullptr) {
        types.push_back(message->self->type);
    }
    for (const sema::LocalInfo* param : message->params) {
        types.push_back(param->type);
    }
    std::vector<llvm::Type*> fields{ptr, builder_.getInt32Ty(), builder_.getInt32Ty()};
    for (llvm::Type* type : body->getFunctionType()->params()) {
        fields.push_back(type);
    }
    llvm::StructType* layout = llvm::StructType::get(context_, fields);
    auto field = [&](llvm::Value* environment, size_t i) { return builder_.CreateStructGEP(layout, environment, static_cast<unsigned>(i + 3)); };

    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    auto begin = [&](llvm::Function* function) {
        function_ = function;
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    };
    auto voidOfPtr = llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false);

    llvm::Function* destroy = llvm::Function::Create(voidOfPtr, llvm::GlobalValue::InternalLinkage, message->symbolName + ".arguments.destroy", module_.get());
    begin(destroy);
    for (size_t i = 0; i < types.size(); ++i) {
        if (sema::needsCleanup(types[i])) {
            releaseValue(builder_.CreateLoad(fields[i + 3], field(destroy->getArg(0), i)), types[i]);
        }
    }
    builder_.CreateRetVoid();
    llvm::GlobalVariable* environmentClass = plainClass(message->symbolName + ".arguments", layout, destroy);

    llvm::Function* thunk = llvm::Function::Create(voidOfPtr, llvm::GlobalValue::InternalLinkage, message->symbolName + ".run", module_.get());
    begin(thunk);
    llvm::Value* task = thunk->getArg(0);
    llvm::Value* environment = builder_.CreateLoad(ptr, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskEnvironmentOffset));
    std::vector<llvm::Value*> args;
    for (size_t i = 0; i < types.size(); ++i) {
        args.push_back(builder_.CreateLoad(fields[i + 3], field(environment, i)));
    }
    const Type* resultType = sema::canonical(message->returnType);
    bool none = resultType->kind == TypeKind::voidType;
    // A failing family's body fails into the task, where `wait` finds it (the area starts zeroed: not failed).
    const Type* failure = message->slotFailureType;
    llvm::Value* area = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskResultOffset);
    if (failure != nullptr) {
        args.push_back(builder_.CreateStructGEP(taskOutcomeType(resultType, failure), area, none ? 0 : 1));
    }
    llvm::Value* result = builder_.CreateCall(body, args);
    if (!none) {
        builder_.CreateStore(result, area);
    }
    builder_.CreateRetVoid();

    begin(start);
    llvm::Value* created = builder_.CreateCall(allocFunction_, {environmentClass}, "arguments");
    for (size_t i = 0; i < types.size(); ++i) {
        llvm::Value* argument = start->getArg(static_cast<unsigned>(i));
        if (sema::needsCleanup(types[i])) {
            retainValue(argument, types[i]);
        }
        builder_.CreateStore(argument, field(created, i));
    }
    uint64_t size = none ? 0 : static_cast<uint64_t>(module_->getDataLayout().getTypeAllocSize(llvmType(resultType)));
    llvm::Value* descriptor = none ? static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(ptr)) : elementDescriptor(resultType);
    if (failure != nullptr) {
        size = static_cast<uint64_t>(module_->getDataLayout().getTypeAllocSize(taskOutcomeType(resultType, failure)));
        descriptor = taskOutcomeDescriptor(resultType, failure);
    }
    llvm::Value* started = nullptr;
    const sema::ClassInfo* shareable = message->owner;
    if (message->extension != nullptr && message->self != nullptr && sema::isClass(message->self->type)) {
        const sema::ClassInfo* extended = sema::canonical(message->self->type)->classInfo;
        shareable = extended->extensionsInside ? extended : nullptr;
    }
    if (message->executor != nullptr) {
        llvm::Function* startOn = runtimeFunction("bobTaskStartOnExecutor", ptr, {ptr, ptr, ptr, ptr, ptr, i64, ptr});
        started = builder_.CreateCall(startOn, {executorAddress(message->executor), executorMessageName(*message), thunk, body, created,
                                                builder_.getInt64(size), descriptor});
    }
    else if (message->isInstance && shareable != nullptr && shareable->isShareable) {
        // Queued on the object: it runs in the object's turn, after what was sent before it.
        llvm::Function* startOn = runtimeFunction("bobTaskStartOn", ptr, {ptr, ptr, ptr, ptr, ptr, i64, ptr});
        started = builder_.CreateCall(startOn, {turnOf(start->getArg(0)), turnName(shareable, message->selector), thunk, body, created,
                                                builder_.getInt64(size), descriptor});
    }
    else {
        llvm::Function* startTask = runtimeFunction("bobTaskStart", ptr, {ptr, ptr, ptr, i64, ptr});
        started = builder_.CreateCall(startTask, {thunk, body, created, builder_.getInt64(size), descriptor});
    }
    // The task holds the environment now.
    builder_.CreateCall(releaseFunction_, {created});
    builder_.CreateRet(started);

    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
}

// Waits for (and frees) the open groups a jump leaves: those begun inside the
// innermost `loopsKept` loops' bodies, or every one for a return.
void Generator::pushGroup(OpenGroup open)
{
    open.scopes = scopes_.size();
    groups_.push_back(open);
}

void Generator::leaveGroup(const OpenGroup& open)
{
    if (open.kind == OpenGroup::Kind::executor) {
        builder_.CreateCall(runtimeFunction("bobExecutorLeave", builder_.getVoidTy(), {builder_.getPtrTy()}), {open.group});
    }
    else if (open.kind == OpenGroup::Kind::group) {
        builder_.CreateCall(runtimeFunction("bobTaskGroupWait", builder_.getVoidTy(), {builder_.getPtrTy()}), {open.group});
    }
    else {
        leaveLockScope(open);
    }
}

llvm::Value* Generator::emitTaskSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    if (send.op == "run:" || send.op == "run:on:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        auto literal = static_cast<const BlockLiteral*>(keyword->arguments[0]);
        // The group holds the pool until it has waited.
        llvm::Value* pool = send.op == "run:on:" ? emitAs(keyword->arguments[1], model_.types.taskPool()) : nullptr;
        llvm::Value* poolArgument = pool != nullptr ? pool : static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(ptr));
        llvm::Value* group = builder_.CreateCall(runtimeFunction("bobTaskGroupCreate", ptr, {ptr}), {poolArgument}, "group");
        pushGroup({model_.blockOf(literal)->params[0], group, pool, loops_.size()});
        const Type* answer = sema::canonical(send.resultType);
        size_t mark = temporaries_.size();
        llvm::Value* value = emitInlinedBlock(literal, answer);
        flushTemporaries(mark);
        groups_.pop_back();
        if (!blockTerminated()) {
            builder_.CreateCall(runtimeFunction("bobTaskGroupWait", builder_.getVoidTy(), {builder_.getPtrTy()}), {group});
        }
        return value;
    }
    if (send.op == "startOnNewThread:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* block = emitAs(keyword->receiver, send.operandType);
        return emitStartThreadWith(block, sema::canonical(send.operandType), emitAs(keyword->arguments[0], model_.threadOptionsClass->type));
    }
    if (send.op == "start:" || send.op == "start:on:" || send.op == "start:onNewThread:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        const sema::LocalInfo* local = model_.localOf(keyword->receiver);
        llvm::Value* group = nullptr;
        llvm::Value* pool = nullptr;
        for (const OpenGroup& open : groups_) {
            if (open.kind == OpenGroup::Kind::group && open.local == local) {
                group = open.group;
                pool = open.pool;
            }
        }
        llvm::Value* block = emitAs(keyword->arguments[0], send.operandType);
        if (send.op == "start:on:") {
            pool = emitAs(keyword->arguments[1], model_.types.taskPool());
        }
        const Type* blockType = sema::canonical(send.operandType);
        llvm::Value* task = send.op == "start:onNewThread:"
                                ? emitStartThreadWith(block, blockType, emitAs(keyword->arguments[1], model_.threadOptionsClass->type))
                                : emitStartTask(block, blockType, false, pool);
        builder_.CreateCall(runtimeFunction("bobTaskGroupAdd", builder_.getVoidTy(), {ptr, ptr}), {group, task});
        return task;
    }
    if (send.op == "pool start:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* pool = emitAs(keyword->receiver, model_.types.taskPool());
        llvm::Value* block = emitAs(keyword->arguments[0], send.operandType);
        return emitStartTask(block, sema::canonical(send.operandType), false, pool);
    }
    if (send.op == "threads:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* threads = emitAs(keyword->arguments[0], model_.types.int64());
        return builder_.CreateCall(runtimeFunction("bobTaskPoolCreate", ptr, {builder_.getInt64Ty()}), {threads});
    }
    llvm::Type* i64 = builder_.getInt64Ty();
    const std::string& op = send.op;
    auto keyword = nodeCast<KeywordSend>(node);
    auto unary = nodeCast<UnarySend>(node);
    const Node* receiver = keyword != nullptr ? keyword->receiver : unary->receiver;
    const Type* operand = sema::canonical(send.operandType);
    llvm::Type* i8 = builder_.getInt8Ty();
    auto loadOwned = [&](llvm::Value* address, const Type* element) {
        llvm::Value* value = builder_.CreateLoad(llvmType(element), address);
        retainValue(value, element);
        return value;
    };

    if (op == "nativeHandle" || op == "duplicateNativeHandle") {
        const sema::ClassInfo* native = model_.nativeThreadClass;
        llvm::Value* handle = nullptr;
        if (send.operandType == model_.types.threadId()) {
            handle = builder_.CreateCall(runtimeFunction("bobThreadNativeHandle", i64, {}), {}, "threadHandle");
        }
        else if (native != nullptr && operand == native->type) {
            llvm::Value* object = emitAs(receiver, native->type);
            handle = builder_.CreateCall(runtimeFunction("bobNativeHandleCheck", i64, {i64}),
                                         {builder_.CreateLoad(i64, fieldAddress(object, &native->fields[0]))}, "threadHandle");
        }
        else {
            handle = builder_.CreateCall(runtimeFunction("bobTaskNativeHandle", i64, {ptr}), {emitAs(receiver, send.operandType)}, "threadHandle");
        }
        if (op == "nativeHandle") {
            return handle;
        }
        handle = builder_.CreateCall(runtimeFunction("bobNativeHandleDuplicate", i64, {i64}), {handle});
        llvm::Value* object = builder_.CreateCall(allocFunction_, {classGlobals_.at(native)}, "nativeThread");
        builder_.CreateStore(handle, fieldAddress(object, &native->fields[0]));
        builder_.CreateCall(initFunctions_.at(native), {object, builder_.getInt64(1)});
        builder_.CreateCall(initsFunctions_.at(native), {object});
        return object;
    }
    if (op == "asNanoseconds") {
        return emitAs(receiver, model_.types.duration());
    }
    if (op == "nanoseconds" || op == "microseconds" || op == "milliseconds" || op == "seconds") {
        llvm::Value* value = emitAs(receiver, send.operandType);
        value = operand->isSigned ? builder_.CreateSExtOrTrunc(value, i64) : builder_.CreateZExtOrTrunc(value, i64);
        int64_t factor = durationFactor(op);
        if (factor == 1) {
            return value;
        }
        llvm::Function* multiply = llvm::Intrinsic::getOrInsertDeclaration(module_.get(), llvm::Intrinsic::smul_with_overflow, {i64});
        llvm::Value* product = builder_.CreateCall(multiply, {value, builder_.getInt64(factor)});
        trapIf(builder_.CreateExtractValue(product, {1}), abi::TrapReason::integerOverflow);
        return builder_.CreateExtractValue(product, {0});
    }
    if (op == "start" || op == "startOnNewThread") {
        return emitStartTask(emitAs(receiver, send.operandType), operand, op == "startOnNewThread");
    }

    llvm::Value* task = emitAs(receiver, send.operandType);
    const Type* result = sema::canonical(operand->inner);
    bool none = result->kind == TypeKind::voidType;
    auto resultAddress = [&] { return builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskResultOffset); };
    llvm::Function* wait = runtimeFunction("bobTaskWait", i8, {ptr, i64});
    if (op == "isDone") {
        llvm::Value* done = builder_.CreateCall(runtimeFunction("bobTaskIsDone", i8, {ptr}), {task});
        return builder_.CreateICmpNE(done, builder_.getInt8(0));
    }
    // A failing task: its error goes to the wait's handler, each wait getting its own reference.
    const Type* failure = operand->key;
    llvm::StructType* outcome = failure != nullptr ? taskOutcomeType(result, failure) : nullptr;
    llvm::StructType* slot = failure != nullptr ? failureSlotType(failure) : nullptr;
    auto slotAddress = [&] { return builder_.CreateStructGEP(outcome, resultAddress(), none ? 0 : 1); };
    auto failedFlag = [&] { return builder_.CreateLoad(builder_.getInt1Ty(), builder_.CreateStructGEP(slot, slotAddress(), 0), "failed"); };
    auto loadError = [&] { return loadOwned(builder_.CreateStructGEP(slot, slotAddress(), 1), failure); };
    std::string failsIn = "Task " + op;
    if (op == "wait") {
        builder_.CreateCall(wait, {task, llvm::ConstantInt::getSigned(i64, -1)});
        auto success = [&]() -> llvm::Value* { return none ? nullptr : loadOwned(resultAddress(), result); };
        if (failure == nullptr) {
            return success();
        }
        return emitOutcome(node, send, failedFlag(), loadError, success, failsIn);
    }

    // wait: d (an optional, or bool for a task with no result) and wait: d ifTimedOut: { … }
    llvm::Value* timeout = emitAs(keyword->arguments[0], model_.types.duration());
    llvm::Value* done = builder_.CreateICmpNE(builder_.CreateCall(wait, {task, timeout}), builder_.getInt8(0));
    if (failure != nullptr) {
        // The flag is only read once the task is done, so nothing races with its writer.
        llvm::BasicBlock* check = llvm::BasicBlock::Create(context_, "task.checkFailed", function_);
        llvm::BasicBlock* checked = llvm::BasicBlock::Create(context_, "task.checked", function_);
        llvm::BasicBlock* before = builder_.GetInsertBlock();
        builder_.CreateCondBr(done, check, checked);
        builder_.SetInsertPoint(check);
        llvm::Value* flag = failedFlag();
        llvm::BasicBlock* checkEnd = builder_.GetInsertBlock();
        builder_.CreateBr(checked);
        builder_.SetInsertPoint(checked);
        llvm::PHINode* failed = builder_.CreatePHI(builder_.getInt1Ty(), 2, "failed");
        failed->addIncoming(builder_.getFalse(), before);
        failed->addIncoming(flag, checkEnd);
        return emitOutcome(node, send, failed, loadError, [&]() { return emitTimedWait(node, send, task, done); }, failsIn);
    }
    return emitTimedWait(node, send, task, done);
}

// The rest of `wait: d` and `wait: d ifTimedOut: { … }` once `done` says whether the task finished in time.
llvm::Value* Generator::emitTimedWait(const Node* node, const sema::SendInfo& send, llvm::Value* task, llvm::Value* done)
{
    auto keyword = static_cast<const KeywordSend*>(node);
    const std::string& op = send.op;
    const Type* operand = sema::canonical(send.operandType);
    const Type* result = sema::canonical(operand->inner);
    bool none = result->kind == TypeKind::voidType;
    auto resultAddress = [&] { return builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskResultOffset); };
    auto loadOwned = [&](llvm::Value* address, const Type* element) {
        llvm::Value* value = builder_.CreateLoad(llvmType(element), address);
        retainValue(value, element);
        return value;
    };
    bool hasBlock = op == "wait:ifTimedOut:";
    if (!hasBlock && none) {
        return done;
    }
    const Type* answer = sema::canonical(send.resultType);
    bool hasValue = answer->kind != TypeKind::voidType;
    llvm::BasicBlock* finished = llvm::BasicBlock::Create(context_, "task.done", function_);
    llvm::BasicBlock* timedOut = llvm::BasicBlock::Create(context_, "task.timedOut", function_);
    llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "task.merge", function_);
    builder_.CreateCondBr(done, finished, timedOut);

    builder_.SetInsertPoint(finished);
    llvm::Value* value = none ? nullptr : loadOwned(resultAddress(), result);
    if (!hasBlock) {
        value = makeOptional(builder_.getTrue(), value, answer);
    }
    llvm::BasicBlock* finishedEnd = builder_.GetInsertBlock();
    builder_.CreateBr(merge);

    builder_.SetInsertPoint(timedOut);
    llvm::Value* fallback = nullptr;
    if (hasBlock) {
        auto literal = static_cast<const BlockLiteral*>(keyword->arguments[1]);
        size_t mark = temporaries_.size();
        fallback = emitInlinedBlock(literal, hasValue ? answer : nullptr);
        flushTemporaries(mark);
    }
    else {
        fallback = defaultValue(answer);
    }
    llvm::BasicBlock* timedOutEnd = builder_.GetInsertBlock();
    bool leaves = blockTerminated();
    if (!leaves) {
        builder_.CreateBr(merge);
    }
    builder_.SetInsertPoint(merge);
    if (!hasValue) {
        return nullptr;
    }
    llvm::PHINode* phi = builder_.CreatePHI(llvmType(answer), 2);
    phi->addIncoming(value, finishedEnd);
    if (!leaves) {
        phi->addIncoming(fallback, timedOutEnd);
    }
    return phi;
}

}
