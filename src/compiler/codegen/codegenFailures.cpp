// Error handling (design §5.6 item 4): failures travel back through ordinary
// returns, in a slot the caller passes; nothing unwinds.

#include "codegenInternal.h"

namespace bob::codegen::detail {

llvm::StructType* Generator::failureSlotType(const Type* errorType)
{
    return llvm::StructType::get(context_, {builder_.getInt1Ty(), llvmType(errorType)});
}

void Generator::appendFailureSlot(const sema::MessageInfo* target, std::vector<llvm::Value*>& args)
{
    if (target == nullptr || target->slotFailureType == nullptr) {
        return;
    }
    llvm::StructType* type = failureSlotType(target->slotFailureType);
    llvm::AllocaInst* slot = entryAlloca(type, "failure");
    builder_.CreateStore(builder_.getFalse(), builder_.CreateStructGEP(type, slot, 0));
    args.push_back(slot);
    lastFailureSlot_ = slot;
}

llvm::Value* Generator::emitFailingSend(const Node* node, const sema::SendInfo& send, const sema::Failure& failure)
{
    lastFailureSlot_ = nullptr;
    llvm::Value* value = emitSend(node, send);
    llvm::Value* slot = lastFailureSlot_;
    // A vtable send may fail with a subclass of the family's slot type; both are a pointer.
    const Type* errorType = failure.errorType;
    llvm::StructType* slotType = failureSlotType(send.target->slotFailureType);
    const Type* result = sema::canonical(send.resultType);
    bool hasValue = value != nullptr && result->kind != TypeKind::voidType;

    llvm::Value* failed = builder_.CreateLoad(builder_.getInt1Ty(), builder_.CreateStructGEP(slotType, slot, 0), "failed");
    llvm::BasicBlock* ok = llvm::BasicBlock::Create(context_, "send.ok", function_);
    llvm::BasicBlock* failedBlock = llvm::BasicBlock::Create(context_, "send.failed", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "send.done", function_);
    builder_.CreateCondBr(failed, failedBlock, ok);

    builder_.SetInsertPoint(ok);
    builder_.CreateBr(done);

    builder_.SetInsertPoint(failedBlock);
    llvm::Value* error = builder_.CreateLoad(llvmType(errorType), builder_.CreateStructGEP(slotType, slot, 1), "error");
    llvm::Value* fallback = nullptr;
    if (failure.handler != nullptr) {
        if (failure.bound != nullptr) {
            storeLocal(failure.bound, error);
        }
        else if (sema::needsCleanup(errorType)) {
            releaseValue(error, errorType);
        }
        size_t mark = temporaries_.size();
        if (hasValue) {
            fallback = emitInlinedBody(failure.handler, result);
        }
        else {
            emitStatements(failure.handler->statements);
        }
        flushTemporaries(mark);
    }
    else {
        enterErrorSection(error);
    }
    llvm::BasicBlock* failEnd = builder_.GetInsertBlock();
    bool failLeaves = blockTerminated();
    if (!failLeaves) {
        builder_.CreateBr(done);
    }

    builder_.SetInsertPoint(done);
    if (!hasValue) {
        return nullptr;
    }
    llvm::PHINode* phi = builder_.CreatePHI(value->getType(), 2);
    phi->addIncoming(value, ok);
    if (!failLeaves) {
        phi->addIncoming(fallback, failEnd);
    }
    return phi;
}

void Generator::enterErrorSection(llvm::Value* owned)
{
    waitForGroups(0, true);
    for (auto it = temporaries_.rbegin(); it != temporaries_.rend(); ++it) {
        releaseValue(it->value, it->type);
    }
    storeLocal(message_->errorLocal, owned);
    builder_.CreateBr(errorBlock_);
}

void Generator::emitFail(const FailStmt* statement)
{
    const sema::Failure* failure = model_.failureOf(statement);
    if (failure == nullptr) {
        return;
    }
    if (failure->toSection) {
        llvm::Value* value = emitOwnedAs(statement->value, message_->sectionErrorType);
        enterErrorSection(value);
        return;
    }
    llvm::Value* value = emitOwnedAs(statement->value, message_->failureType);
    llvm::StructType* slotType = failureSlotType(message_->slotFailureType);
    builder_.CreateStore(value, builder_.CreateStructGEP(slotType, failureSlot_, 1));
    builder_.CreateStore(builder_.getTrue(), builder_.CreateStructGEP(slotType, failureSlot_, 0));
    const Type* returnType = message_->returnType;
    emitReturn(returnType->kind == TypeKind::voidType ? nullptr : defaultValue(returnType), false);
}

void Generator::emitPre(const sema::MessageInfo* message)
{
    // A compiled post needs pre's locals, so pre's statements run then too (its checks only when it's compiled itself).
    if (message->pre == nullptr || (!message->preActive && !message->postActive)) {
        return;
    }
    emitStatements(static_cast<const BlockLiteral*>(message->pre->block)->statements);
}

void Generator::emitPost(const sema::MessageInfo* message)
{
    if (postBlock_ == nullptr) {
        return;
    }
    llvm::BasicBlock* block = postBlock_;
    // A guard's `return` inside the post returns for real.
    postBlock_ = nullptr;
    builder_.SetInsertPoint(block);
    if (message->resultLocal != nullptr && resultSlot_ != nullptr) {
        auto slot = slots_.find(message->resultLocal);
        if (slot != slots_.end()) {
            builder_.CreateStore(builder_.CreateLoad(resultSlot_->getAllocatedType(), resultSlot_), slot->second);
        }
    }
    emitStatements(static_cast<const BlockLiteral*>(message->post->block)->statements);
    if (!blockTerminated()) {
        releaseLocals();
        if (resultSlot_ != nullptr) {
            builder_.CreateRet(builder_.CreateLoad(resultSlot_->getAllocatedType(), resultSlot_, "result"));
        }
        else {
            builder_.CreateRetVoid();
        }
    }
    resultSlot_ = nullptr;
}

llvm::Value* Generator::emitContractCheck(const KeywordSend* send)
{
    const sema::ContractCheck& check = model_.contractChecks.at(send->id);
    if (!check.enabled) {
        return nullptr;
    }
    llvm::Value* holds = emitAs(send->arguments[0], model_.types.boolType());
    llvm::BasicBlock* failed = llvm::BasicBlock::Create(context_, "check.failed", function_);
    llvm::BasicBlock* passed = llvm::BasicBlock::Create(context_, "check.ok", function_);
    builder_.CreateCondBr(holds, passed, failed);
    builder_.SetInsertPoint(failed);
    int32_t part = static_cast<int32_t>(check.isPost ? abi::ContractPart::post : abi::ContractPart::pre);
    if (check.guard != nullptr) {
        if (check.bound != nullptr) {
            const sema::RecordInfo* record = model_.contractFailureRecord.get();
            llvm::Value* value = llvm::UndefValue::get(structType(record));
            value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(llvmType(record->fields[0].type), static_cast<uint64_t>(part)),
                                               {recordSlot(record, 0)});
            value = builder_.CreateInsertValue(value, stringLiteral(check.text), {recordSlot(record, 1)});
            value = builder_.CreateInsertValue(value, builder_.getInt32(check.line), {recordSlot(record, 2)});
            value = builder_.CreateInsertValue(value, builder_.getInt32(check.column), {recordSlot(record, 3)});
            storeLocal(check.bound, value);
        }
        // The guard's `return` answers a stand-in result: no post runs for it.
        llvm::BasicBlock* savedPost = postBlock_;
        postBlock_ = nullptr;
        size_t mark = temporaries_.size();
        emitStatements(check.guard->statements);
        flushTemporaries(mark);
        postBlock_ = savedPost;
        if (!blockTerminated()) {
            builder_.CreateUnreachable();
        }
    }
    else {
        llvm::Type* ptr = builder_.getPtrTy();
        llvm::Type* i32 = builder_.getInt32Ty();
        llvm::CallInst* call = builder_.CreateCall(runtimeFunction("bobContractFailed", builder_.getVoidTy(), {i32, ptr, ptr, ptr, i32, i32}),
                                                   {builder_.getInt32(part), builder_.CreateGlobalString(check.message, "contract.message"),
                                                    builder_.CreateGlobalString(check.text, "contract.text"),
                                                    builder_.CreateGlobalString(check.file, "contract.file"), builder_.getInt32(check.line),
                                                    builder_.getInt32(check.column)});
        call->setDoesNotReturn();
        builder_.CreateUnreachable();
    }
    builder_.SetInsertPoint(passed);
    return nullptr;
}

void Generator::emitErrorSection(const sema::MessageInfo* message)
{
    if (errorBlock_ == nullptr) {
        return;
    }
    builder_.SetInsertPoint(errorBlock_);
    auto literal = static_cast<const BlockLiteral*>(message->errorSection->block);
    emitStatements(literal->statements);
    if (!blockTerminated()) {
        if (message->returnType->kind == TypeKind::voidType) {
            emitReturn(nullptr);
        }
        else {
            builder_.CreateUnreachable();
        }
    }
}

}
