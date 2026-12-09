// Console, Clock and File (design §10.3): each send is a call into the runtime's
// io.cpp. Failures come back as an IoError code in a stack slot and are handled
// like any failing send's.

#include "codegenInternal.h"

namespace bob::codegen::detail {

std::pair<llvm::Value*, llvm::Value*> Generator::ioBytes(const Node* argument, bool writable)
{
    const Type* type = sema::canonical(model_.typeOf(argument));
    if (type->kind == TypeKind::fixedArray) {
        llvm::Value* address = emitAddress(argument);
        if (address == nullptr || !writable) {
            address = address != nullptr ? address : spill(emitAs(argument, type), "bytes");
        }
        return {address, builder_.getInt64(type->count)};
    }
    llvm::Value* value = emitAs(argument, type);
    if (type->kind == TypeKind::slice) {
        return {builder_.CreateExtractValue(value, {0}), builder_.CreateExtractValue(value, {1})};
    }
    if (type->kind == TypeKind::array) {
        llvm::Value* count = arrayCount(value);
        return {builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), value, abi::arrayDataOffset), count};
    }
    return {stringBytesPointer(value), stringCount(value)};
}

// After a runtime call that set `errorSlot` (0, or the IoError + 1): `success` builds
// the result; on failure the IoError goes to the send's `ifFailed:` block or to the
// message's error section, as for any failing send.
llvm::Value* Generator::emitIoOutcome(const Node* node, const sema::SendInfo& send, llvm::Value* errorSlot,
                                      const std::function<llvm::Value*()>& success)
{
    const Type* result = sema::canonical(send.resultType);
    bool hasValue = result->kind != TypeKind::voidType;
    const sema::Failure* failure = model_.failureOf(node);
    llvm::Value* code = builder_.CreateLoad(builder_.getInt32Ty(), errorSlot, "ioError");
    llvm::BasicBlock* ok = llvm::BasicBlock::Create(context_, "io.ok", function_);
    llvm::BasicBlock* failed = llvm::BasicBlock::Create(context_, "io.failed", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "io.done", function_);
    builder_.CreateCondBr(builder_.CreateICmpEQ(code, builder_.getInt32(0)), ok, failed);

    builder_.SetInsertPoint(ok);
    llvm::Value* value = success();
    llvm::BasicBlock* okEnd = builder_.GetInsertBlock();
    builder_.CreateBr(done);

    builder_.SetInsertPoint(failed);
    // The failure starts in the runtime, so its trace starts at the send.
    recordTrace(node, static_cast<int32_t>(abi::TraceKind::fails), (model_.libraryClass != nullptr && send.operandType != nullptr && (send.operandType == model_.libraryClass->type || send.operandType->instance == model_.libraryClass->type) ? "Library " : "File ") + send.op);
    recordTrace(node);
    llvm::Value* error = builder_.CreateSub(code, builder_.getInt32(1), "error");
    llvm::Value* fallback = nullptr;
    if (failure != nullptr && failure->handler != nullptr) {
        if (failure->bound != nullptr) {
            storeLocal(failure->bound, error);
        }
        size_t mark = temporaries_.size();
        if (hasValue) {
            fallback = emitInlinedBody(failure->handler, result);
        }
        else {
            emitStatements(failure->handler->statements);
        }
        flushTemporaries(mark);
    }
    else if (failure != nullptr && failure->toSection) {
        enterErrorSection(error);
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
    phi->addIncoming(value, okEnd);
    if (!failLeaves) {
        phi->addIncoming(fallback, failEnd);
    }
    return phi;
}

llvm::Value* Generator::emitIoSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::Type* voidType = builder_.getVoidTy();
    const Type* string = model_.types.string();
    const std::string& op = send.op;
    auto keyword = nodeCast<KeywordSend>(node);
    auto unary = nodeCast<UnarySend>(node);
    const Node* receiver = keyword != nullptr ? keyword->receiver : unary->receiver;
    const Type* operand = send.operandType;
    auto errorSlot = [&] {
        llvm::AllocaInst* slot = entryAlloca(i32, "ioError.slot");
        builder_.CreateStore(builder_.getInt32(0), slot);
        return slot;
    };

    if (operand->kind == TypeKind::meta && operand->instance == model_.types.console()) {
        if (op == "readLine") {
            llvm::AllocaInst* ok = entryAlloca(i32, "line.ok");
            llvm::Value* line = callStringResult("bobConsoleReadLine", {ptr}, {ok});
            llvm::Value* present = builder_.CreateICmpNE(builder_.CreateLoad(i32, ok), builder_.getInt32(0));
            return makeOptional(present, line, send.resultType);
        }
        if (op == "writeTrace") {
            builder_.CreateCall(runtimeFunction("bobTraceWrite", voidType, {i32}), {builder_.getInt32(model_.errorTraces ? 1 : 0)});
            return nullptr;
        }
        if (op == "trace") {
            return emitTraceSteps();
        }
        int32_t stream = op == "error:" ? static_cast<int32_t>(abi::StreamId::error) : static_cast<int32_t>(abi::StreamId::out);
        llvm::Value* text = stringRef(emitAs(keyword->arguments[0], string));
        builder_.CreateCall(runtimeFunction("bobConsoleWrite", voidType, {i32, ptr, i32}),
                            {builder_.getInt32(stream), text, builder_.getInt32(op == "printLine:" ? 1 : 0)});
        return nullptr;
    }
    if (operand->kind == TypeKind::meta && operand->instance == model_.types.clock()) {
        if (op == "nanoseconds" || op == "wallNanoseconds") {
            return builder_.CreateCall(runtimeFunction(op == "nanoseconds" ? "bobClockNanoseconds" : "bobClockWallNanoseconds", i64, {}), {});
        }
        llvm::Function* now = runtimeFunction("bobClockNanoseconds", i64, {});
        llvm::Value* start = builder_.CreateCall(now, {});
        size_t mark = temporaries_.size();
        emitInlinedBody(static_cast<const BlockLiteral*>(keyword->arguments[0]), model_.types.voidType());
        flushTemporaries(mark);
        if (blockTerminated()) {
            ensureLiveBlock();
            return builder_.getInt64(0);
        }
        return builder_.CreateSub(builder_.CreateCall(now, {}), start, "elapsed");
    }

    // `Library load:` and `classesImplementing:` (design §6.9): the handle is the image.
    if (const sema::ClassInfo* library = model_.libraryClass;
        library != nullptr && (operand == library->type || (operand->kind == TypeKind::meta && operand->instance == library->type))) {
        const sema::FieldInfo* imageField = &library->fields[0];
        if (op == "load:" || op == "loadImage:") {
            llvm::AllocaInst* slot = errorSlot();
            llvm::Value* image = nullptr;
            if (op == "load:") {
                llvm::Value* path = stringRef(emitAs(keyword->arguments[0], string));
                image = builder_.CreateCall(runtimeFunction("bobLibraryLoad", ptr, {ptr, ptr}), {path, slot}, "image");
            }
            else {
                auto [bytes, count] = ioBytes(keyword->arguments[0], false);
                image = builder_.CreateCall(runtimeFunction("bobLibraryLoadImage", ptr, {ptr, i64, ptr}), {bytes, count, slot}, "image");
            }
            return emitIoOutcome(node, send, slot, [&] {
                llvm::Value* object = builder_.CreateCall(allocFunction_, {classGlobals_.at(library)}, "library");
                builder_.CreateStore(builder_.CreatePtrToInt(image, i64), fieldAddress(object, imageField));
                builder_.CreateCall(initFunctions_.at(library), {object, builder_.getInt64(1)});
                builder_.CreateCall(initsFunctions_.at(library), {object});
                return object;
            });
        }
        llvm::Value* object = emitAs(receiver, library->type);
        llvm::Value* image = builder_.CreateIntToPtr(builder_.CreateLoad(i64, fieldAddress(object, imageField)), ptr, "image");
        return builder_.CreateCall(runtimeFunction("bobImageClassesImplementing", ptr, {ptr, ptr}), {image, protocolGlobal(send.classInfo)});
    }

    const sema::ClassInfo* file = model_.fileClass;
    const sema::FieldInfo* handleField = &file->fields[0];
    const std::string& base = op;
    if (operand->kind == TypeKind::meta) {
        llvm::AllocaInst* slot = errorSlot();
        if (base == "readText:") {
            llvm::Value* path = stringRef(emitAs(keyword->arguments[0], string));
            llvm::Value* value = callStringResult("bobFileReadText", {ptr, ptr}, {path, slot});
            return emitIoOutcome(node, send, slot, [&] { return value; });
        }
        if (base == "readBytes:") {
            llvm::Value* path = stringRef(emitAs(keyword->arguments[0], string));
            llvm::Value* value = builder_.CreateCall(runtimeFunction("bobFileReadBytes", ptr, {ptr, ptr}), {path, slot});
            return emitIoOutcome(node, send, slot, [&] { return value; });
        }
        if (base == "write:to:") {
            auto [bytes, count] = ioBytes(keyword->arguments[0], false);
            llvm::Value* path = stringRef(emitAs(keyword->arguments[1], string));
            builder_.CreateCall(runtimeFunction("bobFileWriteAll", voidType, {ptr, ptr, i64, ptr}), {path, bytes, count, slot});
            return emitIoOutcome(node, send, slot, [] { return nullptr; });
        }
        // open:mode:
        llvm::Value* path = stringRef(emitAs(keyword->arguments[0], string));
        llvm::Value* mode = emitAs(keyword->arguments[1], model_.fileModeEnum->type);
        llvm::Value* handle = builder_.CreateCall(runtimeFunction("bobFileOpen", i64, {ptr, i32, ptr}), {path, mode, slot});
        return emitIoOutcome(node, send, slot, [&] {
            llvm::Value* object = builder_.CreateCall(allocFunction_, {classGlobals_.at(file)}, "file");
            builder_.CreateStore(handle, fieldAddress(object, handleField));
            builder_.CreateCall(initFunctions_.at(file), {object, builder_.getInt64(1)});
            builder_.CreateCall(initsFunctions_.at(file), {object});
            return object;
        });
    }

    llvm::Value* object = emitAs(receiver, file->type);
    llvm::Value* handleAddress = fieldAddress(object, handleField);
    llvm::Value* handle = builder_.CreateLoad(i64, handleAddress, "handle");
    if (op == "isOpen") {
        return builder_.CreateICmpNE(handle, builder_.getInt64(0));
    }
    if (op == "close") {
        builder_.CreateCall(runtimeFunction("bobFileClose", voidType, {i64}), {handle});
        builder_.CreateStore(builder_.getInt64(0), handleAddress);
        return nullptr;
    }
    llvm::AllocaInst* slot = errorSlot();
    if (op == "size") {
        llvm::Value* size = builder_.CreateCall(runtimeFunction("bobFileSize", i64, {i64, ptr}), {handle, slot});
        return emitIoOutcome(node, send, slot, [&] { return size; });
    }
    if (base == "readInto:") {
        auto [bytes, count] = ioBytes(keyword->arguments[0], true);
        llvm::Value* read = builder_.CreateCall(runtimeFunction("bobFileRead", i64, {i64, ptr, i64, ptr}), {handle, bytes, count, slot});
        return emitIoOutcome(node, send, slot, [&] { return read; });
    }
    if (base == "write:") {
        auto [bytes, count] = ioBytes(keyword->arguments[0], false);
        builder_.CreateCall(runtimeFunction("bobFileWrite", voidType, {i64, ptr, i64, ptr}), {handle, bytes, count, slot});
        return emitIoOutcome(node, send, slot, [] { return nullptr; });
    }
    // seek:
    llvm::Value* offset = emitAs(keyword->arguments[0], model_.types.int64());
    builder_.CreateCall(runtimeFunction("bobFileSeek", voidType, {i64, i64, ptr}), {handle, offset, slot});
    return emitIoOutcome(node, send, slot, [] { return nullptr; });
}

}
