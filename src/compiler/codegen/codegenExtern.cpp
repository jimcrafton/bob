// C functions (design §6.6): imports, exports, C function pointers made from
// capture-free blocks, and calls through them, on the C ABI of Windows x64 or
// Apple's arm64. bob's own functions pass records as LLVM aggregates; at the
// boundary cPassing says how each travels:
// - Windows: a record of 1, 2, 4 or 8 bytes as an integer of that size, any
//   other by reference to a copy (a result through a hidden sret pointer).
// - macOS, as clang lowers it: one to four equal reals or vectors in as many
//   registers, any other record of up to 16 bytes in integers, a larger one by
//   reference. Integers under 32 bits are widened. LLVM does the rest: the
//   registers, the packed stack, and variadic arguments, which are all on it.

#include "codegenInternal.h"
#include "layout.h"

#include <algorithm>

namespace bob::codegen::detail {

namespace {

// Whether `type` is made of `count` values of one real or vector type (`base`), as arm64's rules see it: vectors
// of 8 or 16 bytes, equal when their sizes are. Padding between them is for the caller to rule out.
bool isHomogeneous(const Type* type, const Type*& base, uint64_t& count)
{
    type = sema::canonical(type);
    if (type->kind == TypeKind::fixedArray) {
        const bool found = type->count > 0 && isHomogeneous(type->inner, base, count);
        count *= type->count;
        return found;
    }
    if (type->kind == TypeKind::record) {
        count = 0;
        for (const sema::FieldInfo& field : type->record->fields) {
            if (sema::sizeOf(field.type) == 0) {
                continue;
            }
            uint64_t inField = 0;
            if (!isHomogeneous(field.type, base, inField)) {
                return false;
            }
            count = type->record->isUnion ? std::max(count, inField) : count + inField;
        }
        return count > 0;
    }
    const bool isVector = type->kind == TypeKind::vector;
    if (type->kind != TypeKind::real && !(isVector && sema::sizeOf(type) <= 16)) {
        return false;
    }
    if (base == nullptr) {
        base = type;
    }
    count = 1;
    return (base->kind == TypeKind::vector) == isVector && sema::sizeOf(base) == sema::sizeOf(type);
}

}

// A record's passing by Apple's arm64 rules.
CPassing Generator::cPassingArm64(const Type* type)
{
    const uint64_t size = module_->getDataLayout().getTypeAllocSize(llvmType(type));
    const Type* base = nullptr;
    uint64_t count = 0;
    if (isHomogeneous(type, base, count) && count <= 4 && sema::sizeOf(base) * count == size) {
        return {CPassing::Kind::coerced, llvm::ArrayType::get(llvmType(base), count)};
    }
    if (size > 16) {
        return {CPassing::Kind::indirect, builder_.getPtrTy()};
    }
    if (size <= 8) {
        return {CPassing::Kind::coerced, builder_.getInt64Ty()};
    }
    // A record aligned to 16 starts at an even register, as an i128 does.
    llvm::Type* pair = llvm::ArrayType::get(builder_.getInt64Ty(), 2);
    return {CPassing::Kind::coerced, sema::alignmentOf(type) >= 16 ? builder_.getInt128Ty() : pair};
}

CPassing Generator::cPassing(const Type* type)
{
    type = sema::canonical(type);
    if (type->kind == TypeKind::record || type->kind == TypeKind::payloadEnum) {
        if (shared_.target == TargetSystem::macos) {
            return cPassingArm64(type);
        }
        uint64_t size = module_->getDataLayout().getTypeAllocSize(llvmType(type));
        if (size == 1 || size == 2 || size == 4 || size == 8) {
            return {CPassing::Kind::coerced, builder_.getIntNTy(static_cast<unsigned>(size * 8))};
        }
        return {CPassing::Kind::indirect, builder_.getPtrTy()};
    }
    // An import's string parameter reaches C as a pointer to a NUL-terminated copy.
    if (sema::isString(type) || (sema::isOptional(type) && sema::isString(type->inner))) {
        return {CPassing::Kind::direct, builder_.getPtrTy()};
    }
    return {CPassing::Kind::direct, llvmType(type)};
}

CSignature Generator::cSignature(const std::vector<const Type*>& params, const Type* result, int fixed)
{
    CSignature signature;
    signature.fixed = fixed;
    signature.paramTypes = params;
    signature.resultType = result;
    signature.widensIntegers = shared_.target == TargetSystem::macos;
    std::vector<llvm::Type*> types;
    llvm::Type* returnType = builder_.getVoidTy();
    if (result->kind != TypeKind::voidType) {
        signature.result = cPassing(result);
        if (signature.result.kind == CPassing::Kind::indirect) {
            signature.sret = true;
            types.push_back(builder_.getPtrTy());
        }
        else {
            returnType = signature.result.type;
        }
    }
    for (size_t i = 0; i < params.size(); ++i) {
        signature.params.push_back(cPassing(params[i]));
        if (fixed < 0 || i < static_cast<size_t>(fixed)) {
            types.push_back(signature.params.back().type);
        }
    }
    signature.type = llvm::FunctionType::get(returnType, types, fixed >= 0);
    return signature;
}

namespace {

// How `type` is widened to a register: C's _Bool is one byte holding 0 or 1, and LLVM's i1 crosses with zeroext;
// where the signature widens integers, so does any under 32 bits.
llvm::Attribute::AttrKind widening(const Type* type, const CSignature& signature)
{
    type = sema::canonical(type);
    if (type->kind == TypeKind::boolType) {
        return llvm::Attribute::ZExt;
    }
    if (!signature.widensIntegers || type->bits >= 32) {
        return llvm::Attribute::None;
    }
    switch (type->kind) {
    case TypeKind::integer:
    case TypeKind::enumType:
        return type->isSigned ? llvm::Attribute::SExt : llvm::Attribute::ZExt;
    case TypeKind::ioPort:
        return llvm::Attribute::ZExt;
    default:
        return llvm::Attribute::None;
    }
}

template <class Target>
void addCAttributes(Target* target, const CSignature& signature, llvm::LLVMContext& context, llvm::Type* resultType)
{
    unsigned offset = signature.sret ? 1 : 0;
    if (signature.sret) {
        target->addParamAttr(0, llvm::Attribute::getWithStructRetType(context, resultType));
        target->addParamAttr(0, llvm::Attribute::NoAlias);
    }
    else if (const llvm::Attribute::AttrKind widened = widening(signature.resultType, signature); widened != llvm::Attribute::None) {
        target->addRetAttr(widened);
    }
    size_t named = signature.fixed < 0 ? signature.paramTypes.size() : static_cast<size_t>(signature.fixed);
    for (size_t i = 0; i < named; ++i) {
        if (const llvm::Attribute::AttrKind widened = widening(signature.paramTypes[i], signature); widened != llvm::Attribute::None) {
            target->addParamAttr(static_cast<unsigned>(i) + offset, widened);
        }
    }
}

}

void Generator::applyCAttributes(llvm::Function* function, const CSignature& signature)
{
    addCAttributes(function, signature, context_, signature.sret ? llvmType(signature.resultType) : nullptr);
}

void Generator::applyCAttributes(llvm::CallInst* call, const CSignature& signature)
{
    addCAttributes(call, signature, context_, signature.sret ? llvmType(signature.resultType) : nullptr);
}

// Room for a record that travels as `passing.type`, which may be the larger (12 bytes go as two i64).
llvm::AllocaInst* Generator::cSlot(const Type* type, const CPassing& passing, const char* name)
{
    llvm::Type* stored = llvmType(type);
    const llvm::DataLayout& layout = module_->getDataLayout();
    const bool isLarger = passing.kind == CPassing::Kind::coerced && layout.getTypeAllocSize(passing.type) > layout.getTypeAllocSize(stored);
    llvm::AllocaInst* slot = entryAlloca(isLarger ? passing.type : stored, name);
    slot->setAlignment(llvm::Align(std::max<uint64_t>({slot->getAlign().value(), layout.getABITypeAlign(stored).value(), 8})));
    return slot;
}

llvm::Value* Generator::toC(llvm::Value* value, const Type* type, const CPassing& passing)
{
    if (passing.kind == CPassing::Kind::direct) {
        return value;
    }
    llvm::AllocaInst* slot = cSlot(type, passing, "c.arg");
    builder_.CreateStore(value, slot);
    if (passing.kind == CPassing::Kind::coerced) {
        return builder_.CreateLoad(passing.type, slot, "c.bits");
    }
    return slot;
}

llvm::Value* Generator::fromC(llvm::Value* value, const Type* type, const CPassing& passing)
{
    switch (passing.kind) {
    case CPassing::Kind::direct:
        return value;
    case CPassing::Kind::coerced: {
        llvm::AllocaInst* slot = cSlot(type, passing, "c.value");
        builder_.CreateStore(value, slot);
        return builder_.CreateLoad(llvmType(type), slot);
    }
    case CPassing::Kind::indirect:
        return builder_.CreateLoad(llvmType(type), value);
    }
    return value;
}

// C's default argument promotions, for a variadic argument.
llvm::Value* Generator::promoteVariadic(llvm::Value* value, const Type* type)
{
    const Type* t = sema::canonical(type);
    if (t->kind == TypeKind::real && t->bits == 32) {
        return builder_.CreateFPExt(value, builder_.getDoubleTy());
    }
    if (value->getType()->isIntegerTy() && value->getType()->getIntegerBitWidth() < 32) {
        bool isSigned = (t->kind == TypeKind::integer || t->kind == TypeKind::enumType) && t->isSigned;
        return builder_.CreateIntCast(value, builder_.getInt32Ty(), isSigned);
    }
    return value;
}

llvm::Value* Generator::emitCCall(llvm::Value* callee, const CSignature& signature, const std::vector<llvm::Value*>& args)
{
    std::vector<llvm::Value*> cArgs;
    llvm::AllocaInst* result = nullptr;
    if (signature.sret) {
        result = entryAlloca(llvmType(signature.resultType), "c.result");
        cArgs.push_back(result);
    }
    for (size_t i = 0; i < args.size(); ++i) {
        llvm::Value* argument = toC(args[i], signature.paramTypes[i], signature.params[i]);
        if (signature.fixed >= 0 && i >= static_cast<size_t>(signature.fixed)) {
            argument = promoteVariadic(argument, signature.paramTypes[i]);
        }
        cArgs.push_back(argument);
    }
    llvm::CallInst* call = builder_.CreateCall(signature.type, callee, cArgs);
    applyCAttributes(call, signature);
    if (signature.sret) {
        return builder_.CreateLoad(llvmType(signature.resultType), result);
    }
    if (signature.resultType->kind == TypeKind::voidType) {
        return nullptr;
    }
    return fromC(call, signature.resultType, signature.result);
}

llvm::Function* Generator::cDefinition(const std::string& name, llvm::FunctionType* type, llvm::GlobalValue::LinkageTypes linkage)
{
    llvm::Function* function = llvm::Function::Create(type, linkage, "", module_.get());
    if (llvm::Function* existing = module_->getFunction(name); existing != nullptr && existing->isDeclaration()) {
        existing->replaceAllUsesWith(function);
        existing->eraseFromParent();
    }
    function->setName(name);
    return function;
}

llvm::Function* Generator::cDeclaration(const std::string& name, const CSignature& signature)
{
    if (llvm::Function* existing = module_->getFunction(name)) {
        return existing;
    }
    llvm::Function* function = llvm::Function::Create(signature.type, llvm::GlobalValue::ExternalLinkage, name, module_.get());
    applyCAttributes(function, signature);
    return function;
}

llvm::Function* Generator::emitCThunk(const std::string& name, llvm::GlobalValue::LinkageTypes linkage, const CSignature& signature,
                                      llvm::Function* target, bool withEnvironment)
{
    llvm::Function* thunk = cDefinition(name, signature.type, linkage);
    applyCAttributes(thunk, signature);
    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    function_ = thunk;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", thunk));

    if (!model_.freestanding) {
        builder_.CreateCall(runtimeFunction("bobThreadEnter", builder_.getVoidTy(), {}));
    }
    unsigned offset = signature.sret ? 1 : 0;
    std::vector<llvm::Value*> args;
    if (withEnvironment) {
        args.push_back(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
    }
    for (size_t i = 0; i < signature.paramTypes.size(); ++i) {
        args.push_back(fromC(thunk->getArg(static_cast<unsigned>(i) + offset), signature.paramTypes[i], signature.params[i]));
    }
    llvm::CallInst* value = builder_.CreateCall(target, args);
    if (signature.sret) {
        builder_.CreateStore(value, thunk->getArg(0));
        builder_.CreateRetVoid();
    }
    else if (signature.resultType->kind == TypeKind::voidType) {
        builder_.CreateRetVoid();
    }
    else {
        builder_.CreateRet(toC(value, signature.resultType, signature.result));
    }

    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return thunk;
}

namespace {

std::vector<const Type*> paramTypesOf(const sema::MessageInfo* message)
{
    std::vector<const Type*> types;
    for (const sema::LocalInfo* param : message->params) {
        types.push_back(param->type);
    }
    return types;
}

}

// The message's own function becomes a small inline wrapper that calls the C
// function, so every bob call site stays an ordinary static call.
void Generator::emitExternImport(const sema::MessageInfo* message)
{
    llvm::Function* wrapper = functions_.at(message);
    wrapper->addFnAttr(llvm::Attribute::AlwaysInline);
    function_ = wrapper;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", wrapper));
    CSignature signature = cSignature(paramTypesOf(message), message->returnType, message->cVariadicFixed);
    std::vector<llvm::Value*> args;
    std::vector<std::pair<llvm::Value*, llvm::Value*>> temporaries;
    for (size_t i = 0; i < message->params.size(); ++i) {
        llvm::Value* argument = wrapper->getArg(static_cast<unsigned>(i));
        const Type* type = sema::canonical(message->params[i]->type);
        if (sema::isString(type) || (sema::isOptional(type) && sema::isString(type->inner))) {
            argument = cStringArgument(argument, type, message->cStringsUtf16, temporaries);
        }
        args.push_back(argument);
    }
    llvm::Value* result = emitCCall(cDeclaration(message->cSymbol, signature), signature, args);
    for (const auto& [converted, buffer] : temporaries) {
        builder_.CreateCall(runtimeFunction("bobCStringFree", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getPtrTy()}), {converted, buffer});
    }
    if (result != nullptr) {
        builder_.CreateRet(result);
    }
    else {
        builder_.CreateRetVoid();
    }
}

// A string for C (design §6.9 step 2): converted into a buffer in this frame when it fits
// (the runtime takes the heap for a longer one), freed after the call; nil is null.
llvm::Value* Generator::cStringArgument(llvm::Value* value, const Type* type, bool utf16, std::vector<std::pair<llvm::Value*, llvm::Value*>>& temporaries)
{
    constexpr uint64_t bufferBytes = 512;
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::AllocaInst* buffer = entryAlloca(llvm::ArrayType::get(builder_.getInt8Ty(), bufferBytes), "c.string");
    buffer->setAlignment(llvm::Align(8));
    uint64_t capacity = utf16 ? bufferBytes / 2 : bufferBytes;
    llvm::Function* convert = runtimeFunction(utf16 ? "bobStringToCUtf16" : "bobStringToCUtf8", ptr, {ptr, ptr, i64});
    llvm::Value* converted = nullptr;
    if (sema::isOptional(type)) {
        llvm::BasicBlock* present = llvm::BasicBlock::Create(context_, "c.string.present", function_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "c.string.done", function_);
        llvm::BasicBlock* before = builder_.GetInsertBlock();
        builder_.CreateCondBr(optionalPresent(value, type), present, done);
        builder_.SetInsertPoint(present);
        llvm::Value* string = optionalValue(value, type);
        llvm::Value* made = builder_.CreateCall(convert, {stringRef(string), buffer, builder_.getInt64(capacity)});
        llvm::BasicBlock* after = builder_.GetInsertBlock();
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
        llvm::PHINode* phi = builder_.CreatePHI(ptr, 2, "c.string.ptr");
        phi->addIncoming(llvm::ConstantPointerNull::get(llvm::PointerType::get(context_, 0)), before);
        phi->addIncoming(made, after);
        converted = phi;
    }
    else {
        converted = builder_.CreateCall(convert, {stringRef(value), buffer, builder_.getInt64(capacity)});
    }
    temporaries.push_back({converted, buffer});
    return converted;
}

void Generator::emitExport(const sema::MessageInfo* message)
{
    CSignature signature = cSignature(paramTypesOf(message), message->returnType);
    emitCThunk(message->cSymbol, llvm::GlobalValue::ExternalLinkage, signature, functions_.at(message), false);
}

llvm::Value* Generator::emitCFunctionBlock(const sema::BlockInfo* info)
{
    llvm::Function* body = emitBlockFunction(info);
    CSignature signature = cSignature(info->type->params, info->type->result);
    return emitCThunk(info->symbolName + ".c", llvm::GlobalValue::InternalLinkage, signature, body, true);
}

llvm::Value* Generator::emitCFunctionInvoke(const Node* node, const sema::SendInfo& send)
{
    const Node* receiver = nullptr;
    std::vector<Node*> arguments;
    if (auto unary = nodeCast<UnarySend>(node)) {
        receiver = unary->receiver;
    }
    else {
        auto keyword = static_cast<const KeywordSend*>(node);
        receiver = keyword->receiver;
        arguments = send.arguments;
    }
    const Type* type = sema::canonical(send.operandType);
    llvm::Value* callee = emitAs(receiver, nullptr);
    if (sema::isOptional(model_.typeOf(receiver))) {
        trapIf(builder_.CreateIsNull(callee), abi::TrapReason::invalidPointer);
    }
    std::vector<llvm::Value*> args;
    std::vector<std::pair<llvm::Value*, llvm::Value*>> temporaries;
    for (size_t i = 0; i < arguments.size(); ++i) {
        const Type* argumentType = sema::canonical(model_.typeOf(arguments[i]));
        bool isText = sema::isString(argumentType) || (sema::isOptional(argumentType) && sema::isString(argumentType->inner));
        if (isText && sema::cTextUnits(type->params[i]) != 0) {
            llvm::Value* string = emitAs(arguments[i], argumentType);
            args.push_back(cStringArgument(string, argumentType, sema::cTextUnits(type->params[i]) == 16, temporaries));
            continue;
        }
        args.push_back(emitAs(arguments[i], type->params[i]));
    }
    llvm::Value* result = emitCCall(callee, cSignature(type->params, type->result), args);
    for (const auto& [converted, buffer] : temporaries) {
        builder_.CreateCall(runtimeFunction("bobCStringFree", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getPtrTy()}), {converted, buffer});
    }
    return result;
}

}
