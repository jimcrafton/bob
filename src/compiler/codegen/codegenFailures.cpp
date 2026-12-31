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
    const Type* result = sema::canonical(send.answers != nullptr ? send.answers : send.resultType);
    bool hasValue = value != nullptr && result->kind != TypeKind::voidType;

    llvm::Value* failed = builder_.CreateLoad(builder_.getInt1Ty(), builder_.CreateStructGEP(slotType, slot, 0), "failed");
    llvm::BasicBlock* ok = llvm::BasicBlock::Create(context_, "send.ok", function_);
    llvm::BasicBlock* failedBlock = llvm::BasicBlock::Create(context_, "send.failed", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "send.done", function_);
    builder_.CreateCondBr(failed, failedBlock, ok);

    builder_.SetInsertPoint(ok);
    if (send.answers != nullptr) {
        value = answerReceiver(node);
    }
    llvm::BasicBlock* okEnd = builder_.GetInsertBlock();
    builder_.CreateBr(done);

    builder_.SetInsertPoint(failedBlock);
    recordTrace(node);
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
        if (hasValue && !failure.discardsValue) {
            fallback = emitInlinedBody(failure.handler, result);
        }
        else {
            emitStatements(failure.handler->statements);
            fallback = hasValue ? llvm::Constant::getNullValue(llvmType(result)) : nullptr;
        }
        flushTemporaries(mark);
    }
    else {
        enterErrorSection(error, errorType);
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
    phi->addIncoming(value, okEnd);
    if (!failLeaves) {
        phi->addIncoming(fallback, failEnd);
    }
    return phi;
}

llvm::Value* Generator::emitOutcome(const Node* node, const sema::SendInfo& send, llvm::Value* failed, const std::function<llvm::Value*()>& error,
                                    const std::function<llvm::Value*()>& success, const std::string& failsIn)
{
    const Type* result = sema::canonical(send.answers != nullptr ? send.answers : send.resultType);
    bool hasValue = result->kind != TypeKind::voidType;
    const sema::Failure* failure = model_.failureOf(node);
    llvm::BasicBlock* ok = llvm::BasicBlock::Create(context_, "outcome.ok", function_);
    llvm::BasicBlock* failedBlock = llvm::BasicBlock::Create(context_, "outcome.failed", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "outcome.done", function_);
    builder_.CreateCondBr(failed, failedBlock, ok);

    builder_.SetInsertPoint(ok);
    llvm::Value* value = success();
    bool okLeaves = blockTerminated();
    if (!okLeaves && send.answers != nullptr) {
        value = answerReceiver(node);
    }
    llvm::BasicBlock* okEnd = builder_.GetInsertBlock();
    if (!okLeaves) {
        builder_.CreateBr(done);
    }

    builder_.SetInsertPoint(failedBlock);
    // The failure started somewhere this thread's trace can't see, so it starts at the send.
    recordTrace(node, static_cast<int32_t>(abi::TraceKind::fails), failsIn);
    recordTrace(node);
    llvm::Value* errorValue = error();
    const Type* errorType = failure != nullptr ? failure->errorType : nullptr;
    llvm::Value* fallback = nullptr;
    if (failure != nullptr && failure->handler != nullptr) {
        if (failure->bound != nullptr) {
            storeLocal(failure->bound, errorValue);
        }
        else if (sema::needsCleanup(errorType)) {
            releaseValue(errorValue, errorType);
        }
        size_t mark = temporaries_.size();
        if (hasValue && !failure->discardsValue) {
            fallback = emitInlinedBody(failure->handler, result);
        }
        else {
            emitStatements(failure->handler->statements);
            fallback = hasValue ? llvm::Constant::getNullValue(llvmType(result)) : nullptr;
        }
        flushTemporaries(mark);
    }
    else if (failure != nullptr && failure->toSection) {
        enterErrorSection(errorValue, errorType);
    }
    else {
        builder_.CreateUnreachable();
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
    llvm::PHINode* phi = builder_.CreatePHI(llvmType(result), 2);
    if (!okLeaves) {
        phi->addIncoming(value, okEnd);
    }
    if (!failLeaves) {
        phi->addIncoming(fallback, failEnd);
    }
    return phi;
}

const Type* Generator::sectionTypeFor(const Type* type) const
{
    const Type* section = message_->sectionErrorType;
    return sema::isErrorUnion(section) ? sema::errorUnionMember(section, type)->payload : section;
}

void Generator::enterErrorSection(llvm::Value* owned, const Type* type)
{
    const Type* held = sectionTypeFor(type);
    owned = widen(owned, type, held);
    if (sema::isErrorUnion(message_->sectionErrorType)) {
        auto layout = llvm::cast<llvm::StructType>(llvmType(message_->sectionErrorType));
        llvm::Value* slot = entryAlloca(layout, "error.union");
        builder_.CreateStore(llvm::Constant::getNullValue(layout), slot);
        uint32_t tag = sema::errorUnionMember(message_->sectionErrorType, held)->ordinal;
        builder_.CreateStore(llvm::ConstantInt::get(layout->getElementType(0), tag), builder_.CreateStructGEP(layout, slot, 0));
        builder_.CreateStore(owned, builder_.CreateStructGEP(layout, slot, 1));
        owned = builder_.CreateLoad(layout, slot);
    }
    FailingExit failing{owned, message_->sectionErrorType};
    leaveScopes(0, &failing);
    for (auto it = temporaries_.rbegin(); it != temporaries_.rend(); ++it) {
        releaseValue(it->value, it->type);
    }
    storeLocal(message_->errorLocal, owned);
    builder_.CreateBr(errorBlock_);
}

void Generator::recordTrace(const Node* node, int32_t kind, const std::string& message)
{
    auto found = model_.errorTraces ? model_.traceSites.find(node->id) : model_.traceSites.end();
    if (found == model_.traceSites.end()) {
        return;
    }
    const sema::TraceSite& site = found->second;
    kind = kind < 0 ? site.kind : kind;
    auto key = std::make_pair(node->id, kind);
    auto cached = traceSites_.find(key);
    llvm::Constant* global = cached != traceSites_.end() ? cached->second : nullptr;
    if (global == nullptr) {
        llvm::Type* i32 = builder_.getInt32Ty();
        auto type = llvm::StructType::get(context_, {i32, i32, i32, stringType(), stringType()});
        llvm::Constant* value = llvm::ConstantStruct::get(
            type, {builder_.getInt32(static_cast<uint32_t>(kind)), builder_.getInt32(static_cast<uint32_t>(site.line)),
                   builder_.getInt32(static_cast<uint32_t>(site.column)), stringLiteral(site.file),
                   stringLiteral(message.empty() ? site.message : message)});
        global = new llvm::GlobalVariable(*module_, type, true, llvm::GlobalValue::PrivateLinkage, value, "trace.site");
        traceSites_[key] = global;
    }
    bool starts = kind == static_cast<int32_t>(abi::TraceKind::fails);
    builder_.CreateCall(runtimeFunction(starts ? "bobTraceFail" : "bobTraceStep", builder_.getVoidTy(), {builder_.getPtrTy()}), {global});
}

// `Console trace`: the current trace as an array of TraceStep, copied out of the runtime's buffer.
llvm::Value* Generator::emitTraceSteps()
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::AllocaInst* slot = entryAlloca(ptr, "trace");
    builder_.CreateStore(llvm::ConstantPointerNull::get(builder_.getPtrTy()), slot);
    if (!model_.errorTraces) {
        return builder_.CreateLoad(ptr, slot);
    }
    llvm::Value* count = builder_.CreateCall(runtimeFunction("bobTraceCount", i32, {}), {}, "steps");
    llvm::BasicBlock* before = builder_.GetInsertBlock();
    llvm::BasicBlock* loop = llvm::BasicBlock::Create(context_, "trace.loop", function_);
    llvm::BasicBlock* body = llvm::BasicBlock::Create(context_, "trace.step", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "trace.done", function_);
    builder_.CreateBr(loop);
    builder_.SetInsertPoint(loop);
    llvm::PHINode* index = builder_.CreatePHI(i32, 2, "i");
    index->addIncoming(builder_.getInt32(0), before);
    builder_.CreateCondBr(builder_.CreateICmpULT(index, count), body, done);
    builder_.SetInsertPoint(body);
    llvm::Value* step = builder_.CreateCall(runtimeFunction("bobTraceAt", ptr, {i32}), {index}, "step");
    builder_.CreateCall(runtimeFunction("bobArrayPush", builder_.getVoidTy(), {ptr, ptr, ptr}),
                        {slot, step, elementDescriptor(model_.traceStepRecord->type)});
    index->addIncoming(builder_.CreateAdd(index, builder_.getInt32(1)), builder_.GetInsertBlock());
    builder_.CreateBr(loop);
    builder_.SetInsertPoint(done);
    return builder_.CreateLoad(ptr, slot);
}

void Generator::emitFail(const FailStmt* statement)
{
    const sema::Failure* failure = model_.failureOf(statement);
    if (failure == nullptr) {
        return;
    }
    recordTrace(statement);
    if (failure->toSection) {
        const Type* type = sectionTypeFor(failure->errorType);
        enterErrorSection(emitOwnedAs(statement->error(), type), type);
        return;
    }
    llvm::Value* value = emitOwnedAs(statement->error(), message_->failureType);
    llvm::StructType* slotType = failureSlotType(message_->slotFailureType);
    builder_.CreateStore(value, builder_.CreateStructGEP(slotType, failureSlot_, 1));
    builder_.CreateStore(builder_.getTrue(), builder_.CreateStructGEP(slotType, failureSlot_, 0));
    if (inContractFunction_ && block_ == nullptr) {
        emitContractExit(ContractStatus::failed, nullptr);
        return;
    }
    const Type* returnType = message_->returnType;
    FailingExit failing{value, message_->failureType};
    failingExit_ = &failing;
    emitReturn(returnType->kind == TypeKind::voidType ? nullptr : defaultValue(returnType), false);
    failingExit_ = nullptr;
}

// A defer's body, emitted at each exit of its scope; `failing` is set on a failure exit.
void Generator::emitDefer(const DeferStmt* defer, const FailingExit* failing)
{
    if (defer->onFailure && failing == nullptr) {
        return;
    }
    auto literal = static_cast<const BlockLiteral*>(defer->block);
    const sema::BlockInfo* info = model_.blockOf(literal);
    if (defer->onFailure && info != nullptr && !info->params.empty()) {
        const sema::LocalInfo* bound = info->params[0];
        if (!isStackOnly(bound)) {
            retainValue(failing->value, failing->type);
        }
        storeLocal(bound, failing->value);
    }
    // Its own exits aren't failures of the scope it cleans up.
    const FailingExit* saved = failingExit_;
    failingExit_ = nullptr;
    size_t mark = temporaries_.size();
    const bool isApart = openCopyScope(literal);
    emitStatements(literal->statements);
    flushTemporaries(mark);
    if (isApart) {
        closeScope();
    }
    failingExit_ = saved;
    ensureLiveBlock();
}

bool Generator::runsPost(const sema::MessageInfo* message)
{
    if (message->post != nullptr && message->postActive) {
        return true;
    }
    for (const sema::MessageInfo* contract : message->inheritedContracts) {
        if ((contract->post != nullptr && contract->postActive) || (contract->imported && contract->exportedPost)) {
            return true;
        }
    }
    return false;
}

void Generator::beginContractTurn()
{
    if (message_->owner == nullptr || !message_->owner->isShareable || message_->self == nullptr || blockTerminated()) {
        return;
    }
    llvm::Value* self = builder_.CreateLoad(builder_.getPtrTy(), slots_.lookup(message_->self), "self");
    contractTurn_ = turnOf(self);
    builder_.CreateCall(runtimeFunction("bobTurnContract", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getInt32Ty()}),
                        {contractTurn_, builder_.getInt32(1)});
}

void Generator::endContractTurn()
{
    if (contractTurn_ == nullptr) {
        return;
    }
    if (!blockTerminated()) {
        builder_.CreateCall(runtimeFunction("bobTurnContract", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getInt32Ty()}),
                            {contractTurn_, builder_.getInt32(static_cast<uint32_t>(-1))});
    }
    contractTurn_ = nullptr;
}

void Generator::emitPre(const sema::MessageInfo* message)
{
    // A compiled post needs pre's locals, so pre's statements run then too (its checks only when it's compiled itself).
    auto run = [&](const sema::MessageInfo* owner) {
        if (owner->imported && owner->exportedPre && !blockTerminated()) {
            runImportedContract(owner, false);
        }
        else if (owner->pre != nullptr && (owner->preActive || owner->postActive) && !blockTerminated()) {
            emitStatements(static_cast<const BlockLiteral*>(owner->pre->block)->statements);
        }
    };
    for (const sema::MessageInfo* contract : message->inheritedContracts) {
        // Its code may be in another module: this is where it's checked.
        locateAt(message->decl->selectorRange);
        beginContractTurn();
        run(contract);
        endContractTurn();
    }
    run(message);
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
    locateEnd(message->decl->body);
    std::vector<const sema::MessageInfo*> owners{message};
    owners.insert(owners.end(), message->inheritedContracts.begin(), message->inheritedContracts.end());
    for (const sema::MessageInfo* owner : owners) {
        if (owner->resultLocal != nullptr && resultSlot_ != nullptr) {
            auto slot = slots_.find(owner->resultLocal);
            if (slot != slots_.end()) {
                builder_.CreateStore(builder_.CreateLoad(resultSlot_->getAllocatedType(), resultSlot_), slot->second);
            }
        }
    }
    for (const sema::MessageInfo* owner : owners) {
        if (owner != message) {
            beginContractTurn();
        }
        if (owner->imported && owner->exportedPost && !blockTerminated()) {
            runImportedContract(owner, true);
        }
        else if (owner->post != nullptr && owner->postActive && !blockTerminated()) {
            emitStatements(static_cast<const BlockLiteral*>(owner->post->block)->statements);
        }
        endContractTurn();
    }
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
    int32_t part = static_cast<int32_t>(check.inBody ? abi::ContractPart::body : check.isPost ? abi::ContractPart::post : abi::ContractPart::pre);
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
    locate(literal);
    emitStatements(literal->statements);
    locateEnd(literal);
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
