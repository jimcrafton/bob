// Contracts other modules run (design §5.6 item 3, decision 6): the unit that writes
// a contract compiles its pre and post into functions of their own, so an
// implementation or override in another module runs them without recompiling
// them; the check text, location and on/off setting stay with that unit.

#include "codegenInternal.h"

#include <algorithm>

namespace bob::codegen::detail {

llvm::Function* Generator::contractFunction(const sema::MessageInfo* message, int part)
{
    auto key = std::make_pair(message, part);
    auto it = contractFunctions_.find(key);
    if (it != contractFunctions_.end()) {
        return it->second;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::FunctionType* type = nullptr;
    if (part == 2) {
        type = llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false);
    }
    else {
        llvm::FunctionType* method = methodType(message);
        std::vector<llvm::Type*> params(method->param_begin(), method->param_begin() + 1 + message->params.size());
        params.push_back(ptr);
        if (part == 1 && message->returnType->kind != TypeKind::voidType) {
            params.push_back(llvmType(message->returnType));
        }
        params.push_back(ptr);
        params.push_back(ptr);
        type = llvm::FunctionType::get(builder_.getInt32Ty(), params, false);
    }
    static const char* const suffixes[] = {".pre", ".post", ".drop"};
    llvm::Function* function =
        llvm::Function::Create(type, message->owner != nullptr && message->owner->isShared ? llvm::GlobalValue::LinkOnceODRLinkage : llvm::GlobalValue::ExternalLinkage,
                               message->symbolName + suffixes[part], module_.get());
    mergeCopies(function);
    contractFunctions_[key] = function;
    return function;
}

void Generator::emitExportedContracts()
{
    for (const auto& message : model_.messages) {
        if (message->imported) {
            continue;
        }
        if (message->exportedPre) {
            emitContractFunction(message.get(), false);
            if (message->frameSize != 0) {
                emitContractDrop(message.get());
            }
        }
        if (message->exportedPost) {
            emitContractFunction(message.get(), true);
        }
    }
}

void Generator::emitContractFunction(const sema::MessageInfo* message, bool isPost)
{
    llvm::Function* function = contractFunction(message, isPost ? 1 : 0);
    const auto& frameLocals = message->frameLocals;
    std::vector<sema::LocalInfo*> own;
    for (sema::LocalInfo* local : message->locals) {
        if (std::find(frameLocals.begin(), frameLocals.end(), local) == frameLocals.end()) {
            own.push_back(local);
        }
    }
    const ast::ContractSection* section = isPost ? message->post : message->pre;
    describeFunction(function, debugName(message) + (isPost ? " post" : " pre"), section != nullptr ? section->range : message->decl->selectorRange, true);
    beginFunction(function, message, own);
    unsigned next = 0;
    builder_.CreateStore(function->getArg(next++), slots_.lookup(message->self));
    for (const sema::LocalInfo* param : message->params) {
        llvm::Value* argument = function->getArg(next++);
        auto slot = slots_.find(param);
        if (slot != slots_.end()) {
            builder_.CreateStore(argument, slot->second);
        }
    }
    llvm::Value* frame = function->getArg(next++);
    for (size_t i = 0; i < frameLocals.size(); ++i) {
        const sema::LocalInfo* local = frameLocals[i];
        llvm::Value* address = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), frame, message->frameOffsets[i], local->name);
        slots_[local] = address;
        frameLocals_.insert(local);
        if (!isPost && isBoxed(local)) {
            builder_.CreateStore(builder_.CreateCall(allocFunction_, {boxClass(local)}, local->name + ".box"), address);
        }
        // Pre's own scopes describe theirs; in post those aren't open.
        if (isPost || local->scope == nullptr) {
            describeLocal(local);
        }
    }
    if (isPost && message->returnType->kind != TypeKind::voidType) {
        llvm::Value* result = function->getArg(next++);
        auto slot = message->resultLocal != nullptr ? slots_.find(message->resultLocal) : slots_.end();
        if (slot != slots_.end()) {
            builder_.CreateStore(result, slot->second);
        }
    }
    failureSlot_ = message->slotFailureType != nullptr ? function->getArg(next) : nullptr;
    ++next;
    contractResult_ = function->getArg(next);
    inContractFunction_ = true;
    errorBlock_ = nullptr;
    postBlock_ = nullptr;
    resultSlot_ = nullptr;

    bool active = isPost ? message->postActive : message->preActive || message->postActive;
    if (active) {
        emitStatements(static_cast<const BlockLiteral*>(section->block)->statements);
    }
    locateEnd(section);
    if (!blockTerminated()) {
        emitContractExit(ContractStatus::proceed, nullptr);
    }
    inContractFunction_ = false;
    contractResult_ = nullptr;
    failureSlot_ = nullptr;
    frameLocals_.clear();
}

void Generator::emitContractDrop(const sema::MessageInfo* message)
{
    llvm::Function* function = contractFunction(message, 2);
    beginFunction(function, message, {});
    llvm::Value* frame = function->getArg(0);
    for (size_t i = 0; i < message->frameLocals.size(); ++i) {
        const sema::LocalInfo* local = message->frameLocals[i];
        llvm::Value* address = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), frame, message->frameOffsets[i], local->name);
        if (isBoxed(local)) {
            builder_.CreateCall(releaseFunction_, {builder_.CreateLoad(builder_.getPtrTy(), address)});
        }
        else if (sema::isValueType(local->type) && sema::needsCleanup(local->type) && !isStackOnly(local)) {
            dropHeld(builder_.CreateLoad(llvmType(local->type), address), local->type, local->ownership);
        }
    }
    builder_.CreateRetVoid();
}

void Generator::emitContractExit(ContractStatus status, llvm::Value* value)
{
    if (value != nullptr) {
        builder_.CreateStore(value, contractResult_);
    }
    releaseLocals();
    builder_.CreateRet(builder_.getInt32(static_cast<uint32_t>(status)));
}

void Generator::openImportedContract(const sema::MessageInfo* contract)
{
    if (!contract->exportedPre || contract->frameSize == 0) {
        return;
    }
    llvm::AllocaInst* frame = entryAlloca(llvm::ArrayType::get(builder_.getInt8Ty(), contract->frameSize), "contract.frame");
    uint64_t align = std::max<uint64_t>(contract->frameAlign, 8);
    frame->setAlignment(llvm::Align(align));
    // Zeroed first: a frame whose pre never ran (an earlier pre left) is dropped too.
    builder_.CreateMemSet(frame, builder_.getInt8(0), contract->frameSize, llvm::MaybeAlign(align));
    contractFrames_.push_back({contract, frame});
}

void Generator::runImportedContract(const sema::MessageInfo* contract, bool isPost)
{
    llvm::Type* ptr = builder_.getPtrTy();
    const sema::MessageInfo* message = message_;
    std::vector<llvm::Value*> args;
    args.push_back(builder_.CreateLoad(ptr, slots_.lookup(message->self), "self"));
    for (size_t i = 0; i < message->params.size(); ++i) {
        const sema::LocalInfo* param = message->params[i];
        auto slot = slots_.find(param);
        args.push_back(slot != slots_.end() ? static_cast<llvm::Value*>(builder_.CreateLoad(llvmType(param->type), slot->second, param->name))
                                            : function_->getArg(static_cast<unsigned>(i) + 1));
    }
    llvm::Value* frame = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    for (const auto& [owner, place] : contractFrames_) {
        if (owner == contract) {
            frame = place;
        }
    }
    args.push_back(frame);
    bool hasResult = message->returnType->kind != TypeKind::voidType;
    if (isPost && hasResult) {
        args.push_back(builder_.CreateLoad(resultSlot_->getAllocatedType(), resultSlot_, "result"));
    }
    llvm::Value* failure = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    llvm::StructType* failureType = nullptr;
    if (contract->slotFailureType != nullptr) {
        failureType = failureSlotType(contract->slotFailureType);
        failure = entryAlloca(failureType, "contract.failure");
        builder_.CreateStore(builder_.getFalse(), builder_.CreateStructGEP(failureType, failure, 0));
    }
    args.push_back(failure);
    llvm::AllocaInst* standIn = hasResult ? entryAlloca(llvmType(message->returnType), "contract.result") : nullptr;
    args.push_back(standIn != nullptr ? static_cast<llvm::Value*>(standIn) : llvm::ConstantPointerNull::get(builder_.getPtrTy()));
    llvm::Value* status = builder_.CreateCall(contractFunction(contract, isPost ? 1 : 0), args, isPost ? "post.status" : "pre.status");

    llvm::BasicBlock* proceed = llvm::BasicBlock::Create(context_, "contract.ok", function_);
    llvm::BasicBlock* returned = llvm::BasicBlock::Create(context_, "contract.returned", function_);
    llvm::SwitchInst* choice = builder_.CreateSwitch(status, proceed, 2);
    choice->addCase(builder_.getInt32(static_cast<uint32_t>(ContractStatus::returned)), returned);

    // A guard's `return`: its stand-in result (owned) is the answer, and no post runs for it.
    builder_.SetInsertPoint(returned);
    emitReturn(standIn != nullptr ? builder_.CreateLoad(standIn->getAllocatedType(), standIn, "stand.in") : nullptr, false);

    if (failureType != nullptr && failureSlot_ != nullptr && message->slotFailureType != nullptr) {
        llvm::BasicBlock* failed = llvm::BasicBlock::Create(context_, "contract.failed", function_);
        choice->addCase(builder_.getInt32(static_cast<uint32_t>(ContractStatus::failed)), failed);
        builder_.SetInsertPoint(failed);
        llvm::Value* error = builder_.CreateLoad(llvmType(contract->slotFailureType), builder_.CreateStructGEP(failureType, failure, 1), "error");
        llvm::Value* value = widen(error, contract->slotFailureType, message->failureType);
        llvm::StructType* ownType = failureSlotType(message->slotFailureType);
        builder_.CreateStore(value, builder_.CreateStructGEP(ownType, failureSlot_, 1));
        builder_.CreateStore(builder_.getTrue(), builder_.CreateStructGEP(ownType, failureSlot_, 0));
        emitReturn(hasResult ? defaultValue(message->returnType) : nullptr, false);
    }
    builder_.SetInsertPoint(proceed);
}

}
