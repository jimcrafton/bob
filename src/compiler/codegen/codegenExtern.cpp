// C functions (design §6.6): imports, exports, C function pointers made from
// capture-free blocks, and calls through them, on the C ABI of Windows x64,
// Linux x86-64 (System V) or Apple's arm64. bob's own functions pass records as LLVM aggregates; at the
// boundary cPassing says how each travels:
// - Windows: a record of 1, 2, 4 or 8 bytes as an integer of that size, any
//   other by reference to a copy (a result through a hidden sret pointer).
// - Linux, as clang lowers it: a record of up to 16 bytes in one or two registers,
//   a real one for each half of 8 bytes that holds only reals, when there are
//   enough left for all of it; any other as a copy on the stack (byval).
//   Integers under 32 bits are widened.
// - macOS, as clang lowers it: one to four equal reals or vectors in as many
//   registers, any other record of up to 16 bytes in integers, a larger one by
//   reference. Integers under 32 bits are widened. LLVM does the rest: the
//   registers, the packed stack, and variadic arguments, which are all on it.

#include "codegenInternal.h"
#include "layout.h"

#include <algorithm>
#include <functional>
#include <type_traits>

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

namespace {

// What System V's rules call the class of each 8 bytes of a record. `vectorRest` continues a vector.
enum class Eightbyte : uint8_t { none, integer, real, vectorRest };

class SystemVRecord {
public:
    // `vectorSize` is the widest vector that may be in a register, in bytes.
    SystemVRecord(const Type* type, uint64_t vectorSize) : vectorSize_(vectorSize), size_(sema::sizeOf(type))
    {
        add(type, 0);
        if (halves_[1] == Eightbyte::vectorRest && halves_[0] != Eightbyte::real) {
            halves_[1] = Eightbyte::real;
        }
        if (size_ > 16 && halves_[1] != Eightbyte::vectorRest) {
            isInMemory_ = true;
        }
    }

    bool isInMemory() const { return isInMemory_; }
    Eightbyte half(int index) const { return halves_[index]; }
    int count(Eightbyte kind) const { return (halves_[0] == kind ? 1 : 0) + (halves_[1] == kind ? 1 : 0); }

private:
    void merge(uint64_t index, Eightbyte kind)
    {
        Eightbyte& half = halves_[index];
        if (half == Eightbyte::none) {
            half = kind;
        }
        else if (half != kind) {
            half = half == Eightbyte::integer || kind == Eightbyte::integer ? Eightbyte::integer : Eightbyte::real;
        }
    }

    void addPart(const Type* type, uint64_t offset, uint64_t wholeSize)
    {
        // Over 16 bytes only a vector can be in a register, however deep it is.
        if (offset % sema::alignmentOf(type) != 0 || (wholeSize > 16 && sema::sizeOf(type) != wholeSize)) {
            isInMemory_ = true;
            return;
        }
        add(type, offset);
    }

    void add(const Type* type, uint64_t offset)
    {
        type = sema::canonical(type);
        const uint64_t size = sema::sizeOf(type);
        if (isInMemory_ || size == 0) {
            return;
        }
        if (size > std::max<uint64_t>(vectorSize_, 16)) {
            isInMemory_ = true;
            return;
        }
        switch (type->kind) {
        case TypeKind::record:
            for (size_t i = 0; i < type->record->fields.size(); ++i) {
                const Type* field = type->record->fields[i].type;
                addPart(field, offset + sema::fieldOffset(type->record, i), type->record->isUnion ? sema::sizeOf(field) : size);
            }
            return;
        case TypeKind::payloadEnum:
            if (size > 16) {
                isInMemory_ = true;
                return;
            }
            merge(offset / 8, Eightbyte::integer);   // the tag
            for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
                if (member.payload != nullptr) {
                    addPart(member.payload, offset + sema::payloadOffset(type), size);
                }
            }
            return;
        case TypeKind::fixedArray:
            for (uint64_t i = 0; i < type->count && !isInMemory_; ++i) {
                addPart(type->inner, offset + i * sema::sizeOf(type->inner), size);
            }
            return;
        case TypeKind::vector:
            merge(0, Eightbyte::real);
            merge(1, Eightbyte::vectorRest);
            return;
        case TypeKind::real:
            merge(offset / 8, Eightbyte::real);
            return;
        default:
            merge(offset / 8, Eightbyte::integer);
            return;
        }
    }

    uint64_t vectorSize_;
    uint64_t size_;
    Eightbyte halves_[2] = {Eightbyte::none, Eightbyte::none};
    bool isInMemory_ = false;
};

}

// A parameter's passing by System V's rules for x86-64. LLVM would put half of a record in the last register and the
// rest on the stack, so the registers are counted here. A wide vector as a variadic argument is never in one.
CPassing Generator::cPassingSystemV(const Type* type, bool isVariadic, CRegisters& left)
{
    type = sema::canonical(type);
    if (type->kind != TypeKind::record && type->kind != TypeKind::payloadEnum) {
        int& registers = type->kind == TypeKind::real ? left.reals : left.integers;
        registers = std::max(registers - 1, 0);
        return cPassing(type);
    }
    const SystemVRecord record(type, isVariadic ? 16 : shared_.vectorSize);
    const int integers = record.count(Eightbyte::integer);
    const int reals = record.count(Eightbyte::real);
    if (record.isInMemory() || integers > left.integers || reals > left.reals) {
        return {CPassing::Kind::onStack, builder_.getPtrTy()};
    }
    left.integers -= integers;
    left.reals -= reals;
    const uint64_t size = sema::sizeOf(type);
    if (record.half(1) == Eightbyte::vectorRest) {
        return {CPassing::Kind::coerced, llvm::FixedVectorType::get(builder_.getFloatTy(), static_cast<unsigned>(size / 4))};
    }
    const auto typeOf = [&](int half) -> llvm::Type* {
        if (record.half(half) != Eightbyte::real) {
            return builder_.getInt64Ty();
        }
        return size - static_cast<uint64_t>(half) * 8 <= 4 ? builder_.getFloatTy() : builder_.getDoubleTy();
    };
    if (record.half(1) == Eightbyte::none) {
        return {CPassing::Kind::coerced, typeOf(0)};
    }
    return {CPassing::Kind::coerced, llvm::StructType::get(typeOf(0), typeOf(1))};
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
    signature.widensIntegers = shared_.target != TargetSystem::windows;
    const bool isSystemV = shared_.target == TargetSystem::linuxGnu;
    CRegisters left;
    std::vector<llvm::Type*> types;
    llvm::Type* returnType = builder_.getVoidTy();
    if (result->kind != TypeKind::voidType) {
        CRegisters forResult;
        signature.result = isSystemV ? cPassingSystemV(result, false, forResult) : cPassing(result);
        if (signature.result.kind == CPassing::Kind::indirect || signature.result.kind == CPassing::Kind::onStack) {
            signature.sret = true;
            --left.integers;
            types.push_back(builder_.getPtrTy());
        }
        else {
            returnType = signature.result.type;
        }
    }
    for (size_t i = 0; i < params.size(); ++i) {
        const bool isVariadic = fixed >= 0 && i >= static_cast<size_t>(fixed);
        signature.params.push_back(isSystemV ? cPassingSystemV(params[i], isVariadic, left) : cPassing(params[i]));
        if (!isVariadic) {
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
void addCAttributes(Target* target, const CSignature& signature, llvm::LLVMContext& context, llvm::Type* resultType,
                    const std::function<llvm::Type*(const Type*)>& llvmType)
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
    // A call says it for its variadic arguments too.
    const size_t described = std::is_same_v<Target, llvm::CallInst> ? signature.params.size() : named;
    for (size_t i = 0; i < described; ++i) {
        if (signature.params[i].kind == CPassing::Kind::onStack) {
            const Type* type = signature.paramTypes[i];
            const unsigned index = static_cast<unsigned>(i) + offset;
            target->addParamAttr(index, llvm::Attribute::getWithByValType(context, llvmType(type)));
            target->addParamAttr(index, llvm::Attribute::getWithAlignment(context, llvm::Align(std::max<uint64_t>(sema::alignmentOf(type), 8))));
        }
    }
}

}

void Generator::applyCAttributes(llvm::Function* function, const CSignature& signature)
{
    addCAttributes(function, signature, context_, signature.sret ? llvmType(signature.resultType) : nullptr, [this](const Type* type) { return llvmType(type); });
}

void Generator::applyCAttributes(llvm::CallInst* call, const CSignature& signature)
{
    addCAttributes(call, signature, context_, signature.sret ? llvmType(signature.resultType) : nullptr, [this](const Type* type) { return llvmType(type); });
}

// Room for a record that travels as `passing.type`, which may be the larger (12 bytes go as two i64).
llvm::AllocaInst* Generator::cSlot(const Type* type, const CPassing& passing, const char* name)
{
    llvm::Type* stored = llvmType(type);
    const llvm::DataLayout& layout = module_->getDataLayout();
    const bool isLarger = passing.kind == CPassing::Kind::coerced && layout.getTypeAllocSize(passing.type) > layout.getTypeAllocSize(stored);
    llvm::AllocaInst* slot = entryAlloca(isLarger ? passing.type : stored, name);
    // A packed record of a vector is less aligned than the vector it travels as.
    const uint64_t passedAlign = passing.kind == CPassing::Kind::coerced ? layout.getABITypeAlign(passing.type).value() : 8;
    slot->setAlignment(llvm::Align(std::max<uint64_t>({slot->getAlign().value(), layout.getABITypeAlign(stored).value(), passedAlign, 8})));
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
    case CPassing::Kind::onStack:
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
