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

// bobTaskStart for a block value (borrowed): answers the task (+1).
llvm::Value* Generator::emitStartTask(llvm::Value* block, const Type* blockType, bool onNewThread)
{
    llvm::Type* ptr = builder_.getPtrTy();
    const Type* resultType = sema::canonical(blockType->result);
    bool none = resultType->kind == TypeKind::voidType;
    uint64_t size = none ? 0 : static_cast<uint64_t>(module_->getDataLayout().getTypeAllocSize(llvmType(resultType)));
    llvm::Value* descriptor = none ? static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(ptr)) : elementDescriptor(resultType);
    llvm::Function* start = runtimeFunction(onNewThread ? "bobTaskStartThread" : "bobTaskStart", ptr, {ptr, ptr, ptr, builder_.getInt64Ty(), ptr});
    return builder_.CreateCall(start, {emitTaskThunk(blockType), builder_.CreateExtractValue(block, {0}), builder_.CreateExtractValue(block, {1}),
                                       builder_.getInt64(size), descriptor});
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
    llvm::Value* result = builder_.CreateCall(body, args);
    const Type* resultType = sema::canonical(message->returnType);
    bool none = resultType->kind == TypeKind::voidType;
    if (!none) {
        builder_.CreateStore(result, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), task, abi::taskResultOffset));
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
    llvm::Function* startTask = runtimeFunction("bobTaskStart", ptr, {ptr, ptr, ptr, i64, ptr});
    llvm::Value* started = builder_.CreateCall(startTask, {thunk, body, created, builder_.getInt64(size), descriptor});
    // The task holds the environment now.
    builder_.CreateCall(releaseFunction_, {created});
    builder_.CreateRet(started);

    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
}

// Waits for (and frees) the open groups a jump leaves: those begun inside the
// innermost `loopsKept` loops' bodies, or every one for a return.
void Generator::waitForGroups(size_t loopsKept, bool all)
{
    llvm::Function* wait = runtimeFunction("bobTaskGroupWait", builder_.getVoidTy(), {builder_.getPtrTy()});
    for (auto it = groups_.rbegin(); it != groups_.rend(); ++it) {
        if (!all && it->loops < loopsKept) {
            break;
        }
        builder_.CreateCall(wait, {it->group});
    }
}

llvm::Value* Generator::emitTaskSend(const Node* node, const sema::SendInfo& send)
{
    if (send.op == "run:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        auto literal = static_cast<const BlockLiteral*>(keyword->arguments[0]);
        llvm::Value* group = builder_.CreateCall(runtimeFunction("bobTaskGroupCreate", builder_.getPtrTy(), {}), {}, "group");
        groups_.push_back({model_.blockOf(literal)->params[0], group, loops_.size()});
        const Type* answer = sema::canonical(send.resultType);
        size_t mark = temporaries_.size();
        llvm::Value* value = nullptr;
        if (answer->kind == TypeKind::voidType) {
            emitStatements(literal->statements);
        }
        else {
            value = emitInlinedBody(literal, answer);
        }
        flushTemporaries(mark);
        groups_.pop_back();
        if (!blockTerminated()) {
            builder_.CreateCall(runtimeFunction("bobTaskGroupWait", builder_.getVoidTy(), {builder_.getPtrTy()}), {group});
        }
        return value;
    }
    if (send.op == "start:") {
        auto keyword = static_cast<const KeywordSend*>(node);
        const sema::LocalInfo* local = model_.localOf(keyword->receiver);
        llvm::Value* group = nullptr;
        for (const OpenGroup& open : groups_) {
            if (open.local == local) {
                group = open.group;
            }
        }
        llvm::Value* task = emitStartTask(emitAs(keyword->arguments[0], send.operandType), sema::canonical(send.operandType), false);
        builder_.CreateCall(runtimeFunction("bobTaskGroupAdd", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getPtrTy()}), {group, task});
        return task;
    }
    llvm::Type* ptr = builder_.getPtrTy();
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
    if (op == "wait") {
        builder_.CreateCall(wait, {task, llvm::ConstantInt::getSigned(i64, -1)});
        return none ? nullptr : loadOwned(resultAddress(), result);
    }

    // wait: d (an optional, or bool for a task with no result) and wait: d ifTimedOut: { … }
    llvm::Value* timeout = emitAs(keyword->arguments[0], model_.types.duration());
    llvm::Value* done = builder_.CreateICmpNE(builder_.CreateCall(wait, {task, timeout}), builder_.getInt8(0));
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
        if (hasValue) {
            fallback = emitInlinedBody(literal, answer);
        }
        else {
            emitStatements(literal->statements);
        }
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
