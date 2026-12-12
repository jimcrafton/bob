// @[atomic] and @[mutex] fields and Semaphore (design §10.4 decision 7).
//
// `totals use: { [t] … }` locks the field's BobMutex and moves its value into `t`
// (no retain), so `t at:put:` changes it in place; every way out of the block moves
// it back and unlocks. `waitUntil:then:` re-tests its condition after each release.

#include "codegenInternal.h"

namespace bob::codegen::detail {

llvm::Type* Generator::fieldStorageType(const sema::FieldInfo& field)
{
    llvm::Type* value = llvmType(field.type);
    if (!field.isMutex && !field.isSpinLock) {
        return value;
    }
    uint32_t lockSize = field.isMutex ? abi::mutexSize : abi::spinLockSize;
    return llvm::StructType::get(context_, {llvm::ArrayType::get(builder_.getInt64Ty(), lockSize / 8), value});
}

llvm::Value* Generator::mutexAddress(llvm::Value* object, const sema::FieldInfo* field)
{
    unsigned first = field->owner->isShareable ? 4 : 3;
    llvm::Value* storage = builder_.CreateStructGEP(objectType(field->owner), object, field->index + first, field->name);
    return builder_.CreateStructGEP(fieldStorageType(*field), storage, 0, field->name + ".lock");
}

// A bool is i1 in registers and a byte in memory; atomics need the byte.
llvm::Value* Generator::atomicLoad(llvm::Value* address, const Type* type)
{
    llvm::Type* value = llvmType(type);
    bool flag = value->isIntegerTy(1);
    llvm::Type* memory = flag ? builder_.getInt8Ty() : value;
    llvm::LoadInst* load = builder_.CreateLoad(memory, address);
    load->setAtomic(llvm::AtomicOrdering::SequentiallyConsistent);
    load->setAlignment(llvm::Align(module_->getDataLayout().getTypeStoreSize(memory)));
    return flag ? builder_.CreateICmpNE(load, builder_.getInt8(0)) : static_cast<llvm::Value*>(load);
}

void Generator::atomicStore(llvm::Value* value, llvm::Value* address)
{
    if (value->getType()->isIntegerTy(1)) {
        value = builder_.CreateZExt(value, builder_.getInt8Ty());
    }
    llvm::StoreInst* store = builder_.CreateStore(value, address);
    store->setAtomic(llvm::AtomicOrdering::SequentiallyConsistent);
    store->setAlignment(llvm::Align(module_->getDataLayout().getTypeStoreSize(value->getType())));
}

llvm::Value* Generator::lockedObject(const Node* receiver)
{
    if (model_.selfFieldRefs.count(receiver->id) != 0) {
        return selfValue();
    }
    if (auto access = nodeCast<FieldAccess>(receiver)) {
        return emitAs(access->receiver, nullptr);
    }
    return emitAs(static_cast<const UnarySend*>(receiver)->receiver, nullptr);
}

void Generator::leaveLockScope(const OpenGroup& open)
{
    llvm::Type* ptr = builder_.getPtrTy();
    if (open.kind == OpenGroup::Kind::semaphore) {
        builder_.CreateCall(runtimeFunction("bobSemaphoreRelease", builder_.getVoidTy(), {ptr}), {open.lock});
        if (!borrowing()) {
            builder_.CreateCall(releaseFunction_, {open.lock});
        }
        return;
    }
    llvm::Type* type = llvmType(open.valueType);
    llvm::Value* slot = addressOf(open.local);
    builder_.CreateStore(builder_.CreateLoad(type, slot), open.value);
    builder_.CreateStore(llvm::Constant::getNullValue(type), slot);
    if (open.kind == OpenGroup::Kind::spinLock) {
        llvm::Type* i64 = builder_.getInt64Ty();
        builder_.CreateCall(runtimeFunction("bobSpinUnlock", builder_.getVoidTy(), {ptr, i64}), {open.lock, builder_.CreateLoad(i64, open.flags)});
    }
    else {
        builder_.CreateCall(runtimeFunction("bobMutexUnlock", builder_.getVoidTy(), {ptr}), {open.lock});
    }
    if (!borrowing()) {
        builder_.CreateCall(releaseFunction_, {open.group});
    }
}

llvm::Value* Generator::emitLockSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::Type* none = builder_.getVoidTy();
    const std::string& op = send.op;
    auto keyword = nodeCast<KeywordSend>(node);
    auto unary = nodeCast<UnarySend>(node);
    const Node* receiver = keyword != nullptr ? keyword->receiver : unary->receiver;
    const Type* semaphore = model_.types.semaphore();

    // Runs an inlined block, answering its value (null for none).
    auto body = [&](const BlockLiteral* literal) -> llvm::Value* {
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
        return value;
    };

    if (send.kind == SendKind::deferredSend) {
        llvm::Value* object = emitAs(receiver, send.operandType);
        builder_.CreateCall(runtimeFunction("bobDeferredQueue", none, {ptr, ptr, ptr}),
                            {fieldAddress(object, send.field), object, functions_.at(send.target)});
        return nullptr;
    }
    if (op == "interrupts runDeferred") {
        return builder_.CreateCall(runtimeFunction("bobDeferredRun", i64, {}), {});
    }
    if (op == "semaphore count:") {
        return builder_.CreateCall(runtimeFunction("bobSemaphoreCreate", ptr, {i64}), {emitAs(keyword->arguments[0], model_.types.int64())});
    }
    if (op == "semaphore acquire" || op == "semaphore release") {
        const char* name = op == "semaphore acquire" ? "bobSemaphoreAcquire" : "bobSemaphoreRelease";
        builder_.CreateCall(runtimeFunction(name, none, {ptr}), {emitAs(receiver, semaphore)});
        return nullptr;
    }
    if (op == "semaphore use:") {
        // Held for the block, which could reassign the variable it came from.
        llvm::Value* held = emitAs(receiver, semaphore);
        if (!borrowing()) {
            builder_.CreateCall(retainFunction_, {held});
        }
        builder_.CreateCall(runtimeFunction("bobSemaphoreAcquire", none, {ptr}), {held});
        OpenGroup open{nullptr, nullptr, nullptr, loops_.size()};
        open.kind = OpenGroup::Kind::semaphore;
        open.lock = held;
        groups_.push_back(open);
        llvm::Value* value = body(static_cast<const BlockLiteral*>(keyword->arguments[0]));
        groups_.pop_back();
        if (!blockTerminated()) {
            leaveLockScope(open);
        }
        return value;
    }

    const sema::FieldInfo* field = send.field;
    const Type* type = field->type;
    llvm::Value* object = lockedObject(receiver);

    if (op.rfind("atomic ", 0) == 0) {
        llvm::Value* address = fieldAddress(object, field);
        llvm::MaybeAlign align(module_->getDataLayout().getTypeStoreSize(llvmType(type) == builder_.getInt1Ty() ? builder_.getInt8Ty() : llvmType(type)));
        auto stored = [&](const Node* argument) {
            llvm::Value* value = emitAs(argument, type);
            return value->getType()->isIntegerTy(1) ? builder_.CreateZExt(value, builder_.getInt8Ty()) : value;
        };
        auto loaded = [&](llvm::Value* value) {
            return llvmType(type)->isIntegerTy(1) ? builder_.CreateICmpNE(value, builder_.getInt8(0)) : value;
        };
        if (op == "atomic add:" || op == "atomic subtract:") {
            bool add = op == "atomic add:";
            llvm::Value* amount = emitAs(keyword->arguments[0], type);
            llvm::Value* old = builder_.CreateAtomicRMW(add ? llvm::AtomicRMWInst::Add : llvm::AtomicRMWInst::Sub, address, amount, align,
                                                        llvm::AtomicOrdering::SequentiallyConsistent);
            bool isSigned = sema::canonical(type)->isSigned;
            llvm::Intrinsic::ID id = add ? (isSigned ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow)
                                         : (isSigned ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow);
            llvm::Function* checked = llvm::Intrinsic::getOrInsertDeclaration(module_.get(), id, {amount->getType()});
            llvm::Value* result = builder_.CreateCall(checked, {old, amount});
            trapIf(builder_.CreateExtractValue(result, {1}), abi::TrapReason::integerOverflow);
            return builder_.CreateExtractValue(result, {0});
        }
        if (op == "atomic exchange:") {
            llvm::Value* old = builder_.CreateAtomicRMW(llvm::AtomicRMWInst::Xchg, address, stored(keyword->arguments[0]), align,
                                                        llvm::AtomicOrdering::SequentiallyConsistent);
            return loaded(old);
        }
        llvm::Value* expected = stored(keyword->arguments[0]);
        llvm::Value* replacement = stored(keyword->arguments[1]);
        llvm::Value* pair = builder_.CreateAtomicCmpXchg(address, expected, replacement, align, llvm::AtomicOrdering::SequentiallyConsistent,
                                                         llvm::AtomicOrdering::SequentiallyConsistent);
        return builder_.CreateExtractValue(pair, {1});
    }

    // A @[mutex] or @[spinLock] field: the object is held until the lock is let go.
    if (!borrowing()) {
        builder_.CreateCall(retainFunction_, {object});
    }
    llvm::Value* lock = mutexAddress(object, field);
    llvm::Value* value = fieldAddress(object, field);
    llvm::Value* name = builder_.CreateGlobalString(field->name, "lock.name");
    llvm::Type* storage = llvmType(type);
    auto moveIn = [&](const sema::LocalInfo* local) { builder_.CreateStore(builder_.CreateLoad(storage, value), addressOf(local)); };
    auto parameter = [&](const Node* argument) { return model_.blockOf(static_cast<const BlockLiteral*>(argument))->params[0]; };
    OpenGroup open{parameter(keyword->arguments[0]), object, nullptr, loops_.size()};
    open.lock = lock;
    open.value = value;
    open.valueType = type;
    if (field->isSpinLock) {
        // Interrupts off while it's held: the flags say whether to turn them back on.
        open.kind = OpenGroup::Kind::spinLock;
        open.flags = entryAlloca(i64, "spinLock.flags");
        builder_.CreateStore(builder_.CreateCall(runtimeFunction("bobSpinLock", i64, {ptr, ptr}), {lock, name}), open.flags);
    }
    else {
        open.kind = OpenGroup::Kind::mutex;
        builder_.CreateCall(runtimeFunction("bobMutexLock", none, {ptr, ptr}), {lock, name});
    }

    if (op == "mutex use:" || op == "spinLock use:") {
        moveIn(open.local);
        groups_.push_back(open);
        llvm::Value* answer = body(static_cast<const BlockLiteral*>(keyword->arguments[0]));
        groups_.pop_back();
        if (!blockTerminated()) {
            leaveLockScope(open);
        }
        return answer;
    }

    // waitUntil: { [v] condition } then: { [v] … }: test, and park until the next release while false.
    auto condition = static_cast<const BlockLiteral*>(keyword->arguments[0]);
    llvm::BasicBlock* test = llvm::BasicBlock::Create(context_, "mutex.test", function_);
    llvm::BasicBlock* park = llvm::BasicBlock::Create(context_, "mutex.park", function_);
    llvm::BasicBlock* run = llvm::BasicBlock::Create(context_, "mutex.run", function_);
    groups_.push_back(open);
    builder_.CreateBr(test);
    builder_.SetInsertPoint(test);
    moveIn(open.local);
    size_t mark = temporaries_.size();
    llvm::Value* ready = emitInlinedBody(condition, model_.types.boolType());
    flushTemporaries(mark);
    if (blockTerminated()) {
        // The condition always leaves (return): nothing parks or runs.
        groups_.pop_back();
        builder_.SetInsertPoint(park);
        builder_.CreateUnreachable();
        builder_.SetInsertPoint(run);
        builder_.CreateUnreachable();
        return nullptr;
    }
    builder_.CreateStore(builder_.CreateLoad(storage, addressOf(open.local)), value);
    builder_.CreateStore(llvm::Constant::getNullValue(storage), addressOf(open.local));
    builder_.CreateCondBr(ready, run, park);
    builder_.SetInsertPoint(park);
    builder_.CreateCall(runtimeFunction("bobMutexWait", none, {ptr, ptr}), {lock, name});
    builder_.CreateBr(test);
    builder_.SetInsertPoint(run);
    open.local = parameter(keyword->arguments[1]);
    groups_.back().local = open.local;
    moveIn(open.local);
    llvm::Value* answer = body(static_cast<const BlockLiteral*>(keyword->arguments[1]));
    groups_.pop_back();
    if (!blockTerminated()) {
        leaveLockScope(open);
    }
    return answer;
}

}
