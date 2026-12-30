// Phase 5: strings, arrays, fixed arrays, dictionaries, hashtables and sets.
// Containers are pointers to runtime buffers (null = empty) with value
// semantics: mutating sends take the variable's address so the runtime can
// copy a shared buffer first. Every send whose result needs cleanup returns
// an owned (+1) value, like message sends.

#include "codegenInternal.h"

#include <llvm/IR/MDBuilder.h>

namespace bob::codegen::detail {

namespace {

llvm::Type* i8(llvm::IRBuilderBase& b)
{
    return b.getInt8Ty();
}

}

llvm::StructType* Generator::stringType()
{
    if (stringType_ == nullptr) {
        stringType_ = llvm::StructType::get(context_, {builder_.getPtrTy(), builder_.getInt64Ty()});
    }
    return stringType_;
}

// An immortal constant { class, refCount, flags = immortal, byteCount, bytes }.
llvm::Constant* Generator::heapStringLiteral(const std::string& text)
{
    if (text.empty()) {
        return llvm::ConstantPointerNull::get(builder_.getPtrTy());
    }
    auto it = stringLiterals_.find(text);
    if (it != stringLiterals_.end()) {
        return it->second;
    }
    // No class: nothing reads an immortal's (it's never freed), and a static pointer into
    // the runtime's data couldn't reach a shared bobrt.dll (design §6.9).
    llvm::Constant* cls = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    llvm::Constant* bytes = llvm::ConstantDataArray::getString(context_, text, false);
    llvm::StructType* layout = llvm::StructType::get(context_, {builder_.getPtrTy(), builder_.getInt32Ty(), builder_.getInt32Ty(),
                                                                builder_.getInt64Ty(), bytes->getType()});
    llvm::Constant* value = llvm::ConstantStruct::get(
        layout, {cls, builder_.getInt32(1), builder_.getInt32(bobObjectImmortal), builder_.getInt64(text.size()), bytes});
    auto global = new llvm::GlobalVariable(*module_, layout, true, llvm::GlobalValue::PrivateLinkage, value,
                                           "bob.string." + std::to_string(stringLiterals_.size()));
    global->setAlignment(llvm::Align(8));
    stringLiterals_[text] = global;
    return global;
}

llvm::Constant* Generator::stringLiteral(const std::string& text)
{
    if (text.size() > bobStringInlineCapacity) {
        return llvm::ConstantStruct::get(stringType(), {heapStringLiteral(text), builder_.getInt64(text.size())});
    }
    // Bytes 0..7 in the word, 8..14 in the info, whose top byte is 0x80 | count.
    uint64_t word = 0;
    uint64_t info = text.empty() ? 0 : bobStringInlineFlag | (uint64_t(text.size()) << 56);
    for (size_t i = 0; i < text.size(); ++i) {
        uint64_t byte = static_cast<uint8_t>(text[i]);
        if (i < 8) {
            word |= byte << (8 * i);
        }
        else {
            info |= byte << (8 * (i - 8));
        }
    }
    llvm::Constant* first = word == 0 ? static_cast<llvm::Constant*>(llvm::ConstantPointerNull::get(builder_.getPtrTy()))
                                      : llvm::ConstantExpr::getIntToPtr(builder_.getInt64(word), builder_.getPtrTy());
    return llvm::ConstantStruct::get(stringType(), {first, builder_.getInt64(info)});
}

llvm::Value* Generator::stringOfObject(llvm::Value* object)
{
    llvm::BasicBlock* from = builder_.GetInsertBlock();
    llvm::BasicBlock* read = llvm::BasicBlock::Create(context_, "string.count", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "string.counted", function_);
    builder_.CreateCondBr(builder_.CreateIsNotNull(object), read, done);
    builder_.SetInsertPoint(read);
    llvm::Value* count = builder_.CreateLoad(builder_.getInt64Ty(), builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), object, abi::stringCountOffset));
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    llvm::PHINode* counted = builder_.CreatePHI(builder_.getInt64Ty(), 2);
    counted->addIncoming(builder_.getInt64(0), from);
    counted->addIncoming(count, read);
    llvm::Value* value = builder_.CreateInsertValue(llvm::UndefValue::get(stringType()), object, {0});
    return builder_.CreateInsertValue(value, counted, {1});
}

llvm::Value* Generator::stringRef(llvm::Value* string)
{
    return spill(string, "string.arg");
}

llvm::Value* Generator::callStringResult(const char* name, std::vector<llvm::Type*> params, std::vector<llvm::Value*> args)
{
    llvm::AllocaInst* out = entryAlloca(stringType(), "string.out");
    params.push_back(builder_.getPtrTy());
    args.push_back(out);
    builder_.CreateCall(runtimeFunction(name, builder_.getVoidTy(), params), args);
    return builder_.CreateLoad(stringType(), out, "string");
}

llvm::Value* Generator::stringObject(llvm::Value* string)
{
    llvm::Value* isInline = builder_.CreateICmpSLT(builder_.CreateExtractValue(string, {1}), builder_.getInt64(0));
    return builder_.CreateSelect(isInline, llvm::ConstantPointerNull::get(builder_.getPtrTy()), builder_.CreateExtractValue(string, {0}));
}

llvm::Value* Generator::stringBytesPointer(llvm::Value* string)
{
    llvm::Value* inlineBytes = stringRef(string);
    llvm::Value* isInline = builder_.CreateICmpSLT(builder_.CreateExtractValue(string, {1}), builder_.getInt64(0));
    llvm::Value* buffer = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), builder_.CreateExtractValue(string, {0}), abi::stringBytesOffset);
    return builder_.CreateSelect(isInline, inlineBytes, buffer, "string.bytes");
}

llvm::GlobalVariable* Generator::enumNameTable(const sema::EnumInfo* info)
{
    llvm::GlobalVariable*& table = enumNameTables_[info];
    if (table == nullptr) {
        std::vector<llvm::Constant*> names;
        for (const sema::EnumMemberInfo& member : info->members) {
            names.push_back(stringLiteral(member.name));
        }
        llvm::ArrayType* arrayType = llvm::ArrayType::get(stringType(), names.size());
        table = new llvm::GlobalVariable(*module_, arrayType, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(arrayType, names),
                                         "bob." + info->name + ".names");
    }
    return table;
}

llvm::Value* Generator::printString(llvm::Value* value, const Type* type)
{
    type = sema::decay(sema::canonical(type));
    if (sema::isString(type)) {
        retainValue(value, type);
        return value;
    }
    if (sema::isInteger(type)) {
        llvm::Value* wide = type->isSigned ? builder_.CreateSExt(value, builder_.getInt64Ty()) : builder_.CreateZExtOrTrunc(value, builder_.getInt64Ty());
        return callStringResult("bobStringFromInteger", {builder_.getInt64Ty(), builder_.getInt32Ty()}, {wide, builder_.getInt32(type->isSigned ? 0 : 1)});
    }
    if (sema::isReal(type)) {
        llvm::Value* wide = type->bits == 32 ? builder_.CreateFPExt(value, builder_.getDoubleTy()) : value;
        return callStringResult("bobStringFromReal", {builder_.getDoubleTy()}, {wide});
    }
    if (type->kind == TypeKind::boolType) {
        return callStringResult("bobStringFromBool", {i8(builder_)}, {builder_.CreateZExt(value, i8(builder_))});
    }
    if (type->kind == TypeKind::character) {
        return callStringResult("bobStringFromChar", {builder_.getInt32Ty()}, {value});
    }
    if (sema::isEnum(type)) {
        llvm::GlobalVariable* table = enumNameTable(type->enumInfo);
        llvm::Value* ordinal = enumOrdinal(value, type->enumInfo);
        return builder_.CreateLoad(stringType(), builder_.CreateGEP(table->getValueType(), table, {builder_.getInt32(0), ordinal}));
    }
    if (sema::isPayloadEnum(type)) {
        return builder_.CreateCall(payloadEnumPrint(type), {spill(value, "print")});
    }
    if (sema::isTuple(type)) {
        return builder_.CreateCall(tuplePrint(type), {spill(value, "print")});
    }
    return llvm::Constant::getNullValue(stringType());
}

llvm::Value* Generator::emitStringSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::Type* i32 = builder_.getInt32Ty();
    const Type* string = model_.types.string();
    auto unary = nodeCast<UnarySend>(node);
    auto binary = nodeCast<BinarySend>(node);
    auto keyword = nodeCast<KeywordSend>(node);
    const Node* receiver = unary != nullptr ? unary->receiver : binary != nullptr ? binary->receiver : keyword != nullptr ? keyword->receiver : nullptr;
    switch (send.kind) {
    case SendKind::stringConcat: {
        std::vector<const Node*> parts;
        collectConcatParts(node, parts);
        if (parts.size() == 2) {
            llvm::Value* left = stringRef(emitAs(parts[0], string));
            llvm::Value* right = stringRef(emitAs(parts[1], string));
            return callStringResult("bobStringConcat", {ptr, ptr}, {left, right});
        }
        llvm::Value* array = emitStringParts(parts, 0);
        return callStringResult("bobStringConcatN", {ptr, i64}, {array, builder_.getInt64(parts.size())});
    }
    case SendKind::stringCompare: {
        llvm::Value* left = stringRef(emitCompared(receiver, binary->argument, string));
        llvm::Value* right = stringRef(emitCompared(binary->argument, nullptr, string));
        if (send.op == "=" || send.op == "<>") {
            llvm::Value* same = builder_.CreateCall(runtimeFunction("bobStringEquals", i8(builder_), {ptr, ptr}), {left, right});
            return send.op == "=" ? builder_.CreateICmpNE(same, builder_.getInt8(0)) : builder_.CreateICmpEQ(same, builder_.getInt8(0));
        }
        llvm::Value* order = builder_.CreateCall(runtimeFunction("bobStringCompare", i32, {ptr, ptr}), {left, right});
        return compare(send.op, order, builder_.getInt32(0), model_.types.int32());
    }
    case SendKind::stringView: {
        llvm::Value* value = emitAs(receiver, string);
        retainValue(value, string);
        return value;
    }
    case SendKind::stringViewCount: {
        llvm::Value* value = emitAs(receiver, send.operandType);
        if (send.op == "bytes") {
            return stringCount(value);
        }
        const char* name = send.op == "codepoints" ? "bobStringCodepointCount" : "bobStringGraphemeCount";
        return builder_.CreateCall(runtimeFunction(name, i64, {ptr}), {stringRef(value)});
    }
    case SendKind::stringByteAt: {
        llvm::Value* value = emitAs(receiver, model_.typeOf(receiver));
        llvm::Value* index = emitAs(keyword->arguments[0], send.operandType);
        llvm::Value* wide = checkedIndex(index, send.operandType, stringCount(value));
        return stringByte(stringBytesPointer(value), wide);
    }
    case SendKind::stringIsEmpty:
        return builder_.CreateICmpEQ(stringCount(emitAs(receiver, string)), builder_.getInt64(0));
    case SendKind::stringPredicate: {
        int kind = send.op == "startsWith:" ? 0 : send.op == "endsWith:" ? 1 : 2;
        llvm::Value* subject = stringRef(emitAs(receiver, string));
        llvm::Value* other = stringRef(emitAs(keyword->arguments[0], string));
        llvm::Value* result = builder_.CreateCall(runtimeFunction("bobStringPredicate", i8(builder_), {ptr, ptr, i32}), {subject, other, builder_.getInt32(kind)});
        return builder_.CreateICmpNE(result, builder_.getInt8(0));
    }
    case SendKind::stringSplit: {
        llvm::Value* subject = stringRef(emitAs(receiver, string));
        llvm::Value* separator = stringRef(emitAs(keyword->arguments[0], string));
        return builder_.CreateCall(runtimeFunction("bobStringSplit", ptr, {ptr, ptr}), {subject, separator});
    }
    case SendKind::stringJoin: {
        llvm::Value* separator = stringRef(emitAs(receiver, string));
        llvm::Value* strings = emitAs(keyword->arguments[0], model_.typeOf(keyword->arguments[0]));
        return callStringResult("bobStringJoin", {ptr, ptr}, {separator, strings});
    }
    case SendKind::stringFromUtf8:
    case SendKind::stringFromUtf8Lossy: {
        bool lossy = send.kind == SendKind::stringFromUtf8Lossy;
        llvm::AllocaInst* ok = entryAlloca(i32, "utf8.ok");
        llvm::Value* bytes = emitAs(keyword->arguments[0], model_.typeOf(keyword->arguments[0]));
        llvm::Value* result = callStringResult("bobStringFromUtf8", {ptr, i32, ptr}, {bytes, builder_.getInt32(lossy ? 1 : 0), ok});
        if (lossy) {
            return result;
        }
        llvm::Value* valid = builder_.CreateICmpNE(builder_.CreateLoad(i32, ok), builder_.getInt32(0));
        return makeOptional(valid, result, send.resultType);
    }
    case SendKind::stringToUtf8:
        return builder_.CreateCall(runtimeFunction("bobStringToUtf8", ptr, {ptr}), {stringRef(emitAs(receiver, string))});
    case SendKind::stringUtf16Count:
        return builder_.CreateCall(runtimeFunction("bobStringUtf16Count", i64, {ptr}), {stringRef(emitAs(receiver, string))});
    case SendKind::stringUtf16Into: {
        llvm::Value* text = stringRef(emitAs(receiver, string));
        auto [units, capacity] = ioBytes(keyword->arguments[0], true);
        return builder_.CreateCall(runtimeFunction("bobStringUtf16Into", i64, {ptr, ptr, i64}), {text, units, capacity});
    }
    case SendKind::stringFromC: {
        // A count of -1 reads up to the NUL.
        const Type* pointer = model_.typeOf(keyword->arguments[0]);
        llvm::Value* units = emitAs(keyword->arguments[0], pointer);
        llvm::Value* count = keyword->arguments.size() > 1 ? emitAs(keyword->arguments[1], model_.types.int64()) : builder_.getInt64(static_cast<uint64_t>(-1));
        const char* name = sema::canonical(send.operandType)->bits == 16 ? "bobStringFromUtf16" : "bobStringFromCString";
        return callStringResult(name, {ptr, i64}, {units, count});
    }
    case SendKind::printString:
        return printString(emitAs(receiver, send.operandType), send.operandType);
    case SendKind::hashValue: {
        // Spread over all the bits, as programs will take the lowest ones.
        llvm::Value* mixed = builder_.CreateMul(valueHash(emitAs(receiver, send.operandType), send.operandType), builder_.getInt64(0x9E3779B97F4A7C15ull));
        return builder_.CreateXor(mixed, builder_.CreateLShr(mixed, builder_.getInt64(32)));
    }
    case SendKind::charValue:
        return emitAs(receiver, send.operandType);
    case SendKind::charFromValue: {
        llvm::Value* value = emitAs(keyword->arguments[0], model_.types.integer(32, false));
        llvm::Value* surrogate = builder_.CreateAnd(builder_.CreateICmpUGE(value, builder_.getInt32(0xD800)), builder_.CreateICmpULE(value, builder_.getInt32(0xDFFF)));
        llvm::Value* ok = builder_.CreateAnd(builder_.CreateICmpULE(value, builder_.getInt32(0x10FFFF)), builder_.CreateNot(surrogate));
        return makeOptional(ok, value, send.resultType);
    }
    case SendKind::stringFromChar:
        return callStringResult("bobStringFromChar", {i32}, {emitAs(receiver, send.operandType)});
    default:
        return nullptr;
    }
}

// ---------------------------------------------------------------------------
// container helpers

llvm::Value* Generator::arrayCount(llvm::Value* array)
{
    llvm::BasicBlock* before = builder_.GetInsertBlock();
    llvm::BasicBlock* load = llvm::BasicBlock::Create(context_, "count.load", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "count.done", function_);
    builder_.CreateCondBr(builder_.CreateICmpEQ(array, llvm::ConstantPointerNull::get(builder_.getPtrTy())), done, load);
    builder_.SetInsertPoint(load);
    llvm::Value* address = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), array, abi::arrayCountOffset);
    llvm::LoadInst* count = builder_.CreateLoad(builder_.getInt64Ty(), address, "count");
    count->setMetadata(llvm::LLVMContext::MD_tbaa, memoryTag("array header"));
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    llvm::PHINode* phi = builder_.CreatePHI(builder_.getInt64Ty(), 2);
    phi->addIncoming(builder_.getInt64(0), before);
    phi->addIncoming(count, load);
    return phi;
}

// Three kinds of memory that never overlap, so that LLVM needn't read an array's variable and its header again
// after each element that's written. Everything else has no tag, and may overlap any of them.
llvm::MDNode* Generator::memoryTag(const char* kind)
{
    llvm::MDBuilder metadata(context_);
    llvm::MDNode* type = metadata.createTBAAScalarTypeNode(kind, metadata.createTBAARoot("bob arrays"));
    return metadata.createTBAAStructTagNode(type, type, 0);
}

// `array` as just read from its variable (or a field or element that holds it).
void Generator::noteArrayRead(llvm::Value* array)
{
    if (auto load = llvm::dyn_cast<llvm::LoadInst>(array); load != nullptr && !load->isAtomic()) {
        load->setMetadata(llvm::LLVMContext::MD_tbaa, memoryTag("array variable"));
    }
}

// Numbers and strings only: another element may hold an array itself. And not bytes, which may be a pool that
// anything is placed in through pointers.
void Generator::noteElementAccess(llvm::Value* access, const Type* element)
{
    element = sema::decay(sema::canonical(element));
    const bool isNumber = (sema::isInteger(element) || sema::isFloating(element)) && module_->getDataLayout().getTypeStoreSize(llvmType(element)) > 1;
    if (isNumber || sema::isString(element)) {
        llvm::cast<llvm::Instruction>(access)->setMetadata(llvm::LLVMContext::MD_tbaa, memoryTag("array element"));
    }
}

// Where the elements of the array in the variable at `address` start, once it's the only one holding it. `array` is
// what the variable holds, and isn't empty. bobArrayMakeUnique with its usual case inline, when that's worth the code.
llvm::Value* Generator::uniqueArrayData(llvm::Value* address, llvm::Value* array, const Type* element)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    auto makeUnique = [&] {
        return builder_.CreateCall(runtimeFunction("bobArrayMakeUnique", ptr, {ptr, ptr}), {address, elementDescriptor(element)});
    };
    if (!shared_.optimized) {
        return makeUnique();
    }
    // The count and the flags after it in one read. Other threads may count while it's shared.
    static_assert(offsetof(BobObjectHeader, refCount) == 8 && offsetof(BobObjectHeader, flags) == 12 && bobObjectImmortal == 1);
    llvm::LoadInst* word = builder_.CreateAlignedLoad(i64, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), array, 8), llvm::Align(8), "references");
    word->setAtomic(llvm::AtomicOrdering::Unordered);
    word->setMetadata(llvm::LLVMContext::MD_tbaa, memoryTag("array header"));
    llvm::Value* unique = builder_.CreateICmpEQ(builder_.CreateAnd(word, builder_.getInt64(0x1FFFFFFFF)), builder_.getInt64(1));
    llvm::BasicBlock* before = builder_.GetInsertBlock();
    llvm::BasicBlock* shared = llvm::BasicBlock::Create(context_, "array.shared", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "array.unique", function_);
    llvm::Value* data = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), array, abi::arrayDataOffset);
    builder_.CreateCondBr(unique, done, shared, llvm::MDBuilder(context_).createLikelyBranchWeights());
    builder_.SetInsertPoint(shared);
    makeUnique()->addFnAttr(llvm::Attribute::Cold);
    // Read again here, not taken from the call: LLVM can then keep the array in a register on the usual path.
    llvm::LoadInst* now = builder_.CreateLoad(ptr, address);
    noteArrayRead(now);
    llvm::Value* copied = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), now, abi::arrayDataOffset);
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    llvm::PHINode* phi = builder_.CreatePHI(ptr, 2);
    phi->addIncoming(data, before);
    phi->addIncoming(copied, shared);
    return phi;
}

// A string that's only looked at by a comparison. Read from where it stays until then, it isn't retained: `next`,
// evaluated after it, can't change that place.
llvm::Value* Generator::emitCompared(const Node* node, const Node* next, const Type* type)
{
    bool stays = canBorrow(node);
    if (auto at = nodeCast<KeywordSend>(node); at != nullptr && !stays) {
        const sema::SendInfo* send = model_.sendOf(at);
        const bool isArray = send != nullptr && send->kind == SendKind::containerAt && sema::canonical(model_.typeOf(at->receiver))->kind == TypeKind::array &&
                             canBorrow(at->receiver);
        const bool isSlice = send != nullptr && send->kind == SendKind::sliceAt && changesNothing(at->receiver);
        stays = (isArray || isSlice) && send->answers == nullptr && model_.failureOf(at) == nullptr && model_.compileTimeNodes.count(at->id) == 0 &&
                changesNothing(at->arguments[0]);
    }
    if (!stays || (next != nullptr && !changesNothing(next))) {
        return emitAs(node, type);
    }
    borrowedReads_.insert(node);
    llvm::Value* value = emitAs(node, type);
    borrowedReads_.erase(node);
    return value;
}

// From the value alone: inline, the top byte's low seven bits; else the info word.
llvm::Value* Generator::stringCount(llvm::Value* string)
{
    llvm::Value* info = builder_.CreateExtractValue(string, {1}, "string.info");
    llvm::Value* isInline = builder_.CreateICmpSLT(info, builder_.getInt64(0));
    llvm::Value* inlineCount = builder_.CreateAnd(builder_.CreateLShr(info, 56), builder_.getInt64(0x7F));
    return builder_.CreateSelect(isInline, inlineCount, info, "byteCount");
}

llvm::Value* Generator::stringByte(llvm::Value* bytes, llvm::Value* index)
{
    return builder_.CreateLoad(builder_.getInt8Ty(), builder_.CreateInBoundsGEP(builder_.getInt8Ty(), bytes, {index}), "byte");
}

void Generator::collectConcatParts(const Node* node, std::vector<const Node*>& parts) const
{
    auto binary = nodeCast<BinarySend>(node);
    const sema::SendInfo* send = binary != nullptr ? model_.sendOf(binary) : nullptr;
    if (send != nullptr && send->kind == SendKind::stringConcat) {
        collectConcatParts(binary->receiver, parts);
        collectConcatParts(binary->argument, parts);
        return;
    }
    parts.push_back(node);
}

llvm::Value* Generator::emitStringParts(const std::vector<const Node*>& parts, size_t first)
{
    auto* arrayType = llvm::ArrayType::get(stringType(), parts.size() - first);
    llvm::AllocaInst* array = entryAlloca(arrayType, "parts");
    for (size_t i = first; i < parts.size(); ++i) {
        llvm::Value* part = emitAs(parts[i], model_.types.string());
        builder_.CreateStore(part, builder_.CreateConstInBoundsGEP2_32(arrayType, array, 0, static_cast<unsigned>(i - first)));
    }
    return array;
}

llvm::Value* Generator::emitInterpolatedString(const InterpolatedString* literal)
{
    const Type* string = model_.types.string();
    if (literal->parts.size() == 1) {
        const Node* part = literal->parts[0];
        const Type* type = model_.typeOf(part);
        return sema::isString(sema::decay(sema::canonical(type))) ? emitOwnedAs(part, string) : printString(emitAs(part, type), type);
    }
    std::vector<llvm::Value*> values;
    for (const Node* part : literal->parts) {
        const Type* type = model_.typeOf(part);
        if (sema::isString(sema::decay(sema::canonical(type)))) {
            values.push_back(emitAs(part, string));
            continue;
        }
        llvm::Value* text = printString(emitAs(part, type), type);
        addTemporary(text, string);
        values.push_back(text);
    }
    llvm::Type* ptr = builder_.getPtrTy();
    if (values.size() == 2) {
        return callStringResult("bobStringConcat", {ptr, ptr}, {stringRef(values[0]), stringRef(values[1])});
    }
    auto* arrayType = llvm::ArrayType::get(stringType(), values.size());
    llvm::AllocaInst* array = entryAlloca(arrayType, "parts");
    for (size_t i = 0; i < values.size(); ++i) {
        builder_.CreateStore(values[i], builder_.CreateConstInBoundsGEP2_32(arrayType, array, 0, static_cast<unsigned>(i)));
    }
    return callStringResult("bobStringConcatN", {ptr, builder_.getInt64Ty()}, {array, builder_.getInt64(values.size())});
}

bool Generator::isSamePlace(const Node* a, const Node* b) const
{
    if (a == nullptr || b == nullptr || a->kind != b->kind) {
        return false;
    }
    if (a->kind == NodeKind::identifier || a->kind == NodeKind::selfExpr) {
        auto first = model_.selfFieldRefs.find(a->id);
        auto second = model_.selfFieldRefs.find(b->id);
        if (first != model_.selfFieldRefs.end() || second != model_.selfFieldRefs.end()) {
            return first != model_.selfFieldRefs.end() && second != model_.selfFieldRefs.end() && first->second == second->second;
        }
        return model_.localOf(a) != nullptr && model_.localOf(a) == model_.localOf(b);
    }
    auto first = nodeCast<FieldAccess>(a);
    return first != nullptr && model_.fieldOf(first) != nullptr && model_.fieldOf(first) == model_.fieldOf(b) &&
           isSamePlace(first->receiver, static_cast<const FieldAccess*>(b)->receiver);
}

// `s := s + …`: grows the string where it is when nothing else holds it.
bool Generator::emitStringAppend(const Assignment* assignment)
{
    const Node* target = assignment->target;
    auto binary = nodeCast<BinarySend>(assignment->value);
    const sema::SendInfo* send = binary != nullptr ? model_.sendOf(binary) : nullptr;
    if (send == nullptr || send->kind != SendKind::stringConcat || model_.implicitDeclarations.count(assignment->id) != 0) {
        return false;
    }
    const Type* string = model_.types.string();
    std::vector<const Node*> parts;
    collectConcatParts(binary, parts);
    if (!sema::isString(model_.typeOf(target)) || !canBorrow(target) || isStackOnlyValue(target) || throughPointer(target) ||
        !isSamePlace(target, parts[0])) {
        return false;
    }
    llvm::Value* address = emitAddress(target);
    llvm::Value* array = nullptr;
    if (std::all_of(parts.begin() + 1, parts.end(), [&](const Node* part) { return changesNothing(part); })) {
        array = emitStringParts(parts, 1);
    }
    else {
        // The other parts may change the place: it gets back what was read before them, whose
        // only reference that is again when they didn't.
        llvm::Value* before = builder_.CreateLoad(llvmType(string), address, "before");
        retainValue(before, string);
        size_t mark = temporaries_.size();
        addTemporary(before, string);
        array = emitStringParts(parts, 1);
        temporaries_.erase(temporaries_.begin() + static_cast<std::ptrdiff_t>(mark));
        storeReference(address, before, string);
    }
    builder_.CreateCall(runtimeFunction("bobStringAppend", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getPtrTy(), builder_.getInt64Ty()}),
                        {address, array, builder_.getInt64(parts.size() - 1)});
    return true;
}

llvm::Value* Generator::arrayElementAddress(llvm::Value* array, llvm::Value* index, const Type* element)
{
    llvm::Value* data = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), array, abi::arrayDataOffset);
    return builder_.CreateInBoundsGEP(llvmType(element), data, {index});
}

llvm::Value* Generator::checkedIndex(llvm::Value* index, const Type* indexType, llvm::Value* count)
{
    indexType = sema::decay(indexType);
    llvm::Value* wide = indexType->isSigned ? builder_.CreateSExtOrTrunc(index, builder_.getInt64Ty()) : builder_.CreateZExtOrTrunc(index, builder_.getInt64Ty());
    // Unsigned compare: a negative index is huge, so one test covers both ends.
    trapIf(builder_.CreateICmpUGE(wide, count), abi::TrapReason::indexOutOfRange);
    return wide;
}

llvm::Value* Generator::fixedIndex(llvm::Value* index, const Type* fixedType)
{
    const Type* key = sema::canonical(fixedType->key);
    llvm::Type* i64 = builder_.getInt64Ty();
    if (sema::isEnum(key)) {
        return builder_.CreateZExt(enumOrdinal(index, key->enumInfo), i64);
    }
    if (sema::isEnum(key->inner)) {
        return builder_.CreateZExt(builder_.CreateSub(enumOrdinal(index, key->enumInfo), builder_.getInt32(static_cast<uint32_t>(key->low))), i64);
    }
    llvm::Value* wide = key->isSigned ? builder_.CreateSExt(index, i64) : builder_.CreateZExt(index, i64);
    return builder_.CreateSub(wide, builder_.getInt64(static_cast<uint64_t>(key->low)));
}

llvm::Value* Generator::emitArrayLiteral(const ArrayLiteral* literal, const sema::SendInfo& send)
{
    const Type* type = sema::canonical(send.resultType);
    llvm::Type* ptr = builder_.getPtrTy();
    if (send.kind == SendKind::fixedArrayLiteral) {
        llvm::Value* value = llvm::UndefValue::get(llvmType(type));
        for (size_t i = 0; i < literal->elements.size() && i < type->count; ++i) {
            value = builder_.CreateInsertValue(value, emitOwnedAs(literal->elements[i], type->inner), {static_cast<unsigned>(i)});
        }
        return value;
    }
    if (literal->elements.empty() || type->pending) {
        return llvm::ConstantPointerNull::get(builder_.getPtrTy());
    }
    llvm::AllocaInst* slot = entryAlloca(ptr, "literal");
    builder_.CreateStore(llvm::ConstantPointerNull::get(builder_.getPtrTy()), slot);
    llvm::Constant* descriptor = elementDescriptor(type->inner);
    for (const Node* element : literal->elements) {
        llvm::Value* owned = spill(emitOwnedAs(element, type->inner), "element");
        if (send.kind == SendKind::setLiteral) {
            builder_.CreateCall(runtimeFunction("bobTableAtPut", builder_.getVoidTy(), {ptr, ptr, ptr, ptr, ptr}),
                                {slot, owned, llvm::ConstantPointerNull::get(builder_.getPtrTy()), descriptor, llvm::ConstantPointerNull::get(builder_.getPtrTy())});
        }
        else {
            builder_.CreateCall(runtimeFunction("bobArrayPush", builder_.getVoidTy(), {ptr, ptr, ptr}), {slot, owned, descriptor});
        }
    }
    return builder_.CreateLoad(ptr, slot);
}

// ---------------------------------------------------------------------------
// container sends

llvm::Value* Generator::emitContainerSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::Type* voidType = builder_.getVoidTy();
    llvm::Constant* none = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    auto unary = nodeCast<UnarySend>(node);
    auto keyword = nodeCast<KeywordSend>(node);
    const Node* receiver = unary != nullptr ? unary->receiver : keyword != nullptr ? keyword->receiver : nullptr;
    const Type* type = sema::canonical(send.operandType);
    auto isTable = [](const Type* t) {
        return t->kind == TypeKind::dictionary || t->kind == TypeKind::hashtable || (t->kind == TypeKind::set && !sema::isBitSet(t));
    };
    auto valueDescriptor = [&](const Type* t) -> llvm::Constant* {
        return t->kind == TypeKind::set ? static_cast<llvm::Constant*>(none) : elementDescriptor(t->inner);
    };
    auto keyType = [&](const Type* t) { return t->kind == TypeKind::set ? t->inner : t->key; };
    // Loads a copy of the element at `address` (owned).
    auto loadOwned = [&](llvm::Value* address, const Type* element) {
        llvm::Value* value = builder_.CreateLoad(llvmType(element), address);
        retainValue(value, element);
        return value;
    };

    switch (send.kind) {
    case SendKind::arrayLiteral:
    case SendKind::setLiteral:
    case SendKind::fixedArrayLiteral:
        return emitArrayLiteral(static_cast<const ArrayLiteral*>(node), send);
    case SendKind::tupleLiteral:
        return emitTupleLiteral(node, send);
    case SendKind::containerCount:
    case SendKind::containerIsEmpty: {
        llvm::Value* count = nullptr;
        if (type->kind == TypeKind::fixedArray) {
            count = builder_.getInt64(type->count);
        }
        else if (isTable(type)) {
            count = builder_.CreateCall(runtimeFunction("bobTableCount", i64, {ptr}), {emitReadContainer(receiver, type)});
        }
        else {
            count = arrayCount(emitReadContainer(receiver, type));
        }
        return send.kind == SendKind::containerCount ? count : builder_.CreateICmpEQ(count, builder_.getInt64(0));
    }
    case SendKind::containerAt:
    case SendKind::containerAtIfAbsent: {
        if (type->kind == TypeKind::array) {
            llvm::Value* array = emitReadContainer(receiver, type, keyword->arguments);
            noteArrayRead(array);
            llvm::Value* index = checkedIndex(emitAs(keyword->arguments[0], model_.typeOf(keyword->arguments[0])), model_.typeOf(keyword->arguments[0]),
                                              arrayCount(array));
            llvm::Value* element = builder_.CreateLoad(llvmType(type->inner), arrayElementAddress(array, index, type->inner));
            noteElementAccess(element, type->inner);
            if (borrowedReads_.count(node) == 0) {
                retainValue(element, type->inner);
            }
            return element;
        }
        if (type->kind == TypeKind::fixedArray) {
            llvm::Value* index = fixedIndex(emitAs(keyword->arguments[0], type->key), type);
            llvm::Value* base = emitAddress(receiver);
            if (base == nullptr) {
                base = spill(emitAs(receiver, type), "fixed");
            }
            return loadOwned(builder_.CreateInBoundsGEP(llvmType(type), base, {builder_.getInt64(0), index}), type->inner);
        }
        const Type* value = type->inner;
        size_t tableMark = temporaries_.size();
        llvm::Value* table = emitReadContainer(receiver, type, {keyword->arguments[0]});
        llvm::Value* key = spill(emitAs(keyword->arguments[0], keyType(type)), "key");
        llvm::Value* found = builder_.CreateCall(runtimeFunction("bobTableAt", ptr, {ptr, ptr}), {table, key});
        llvm::BasicBlock* hit = llvm::BasicBlock::Create(context_, "at.found", function_);
        llvm::BasicBlock* miss = llvm::BasicBlock::Create(context_, "at.missing", function_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "at.done", function_);
        builder_.CreateCondBr(builder_.CreateICmpNE(found, none), hit, miss);
        // Before the block for a missing key, which may add it.
        const std::vector<Temporary> containers = takeContainers(tableMark);
        auto releaseContainers = [&] {
            for (const Temporary& container : containers) {
                releaseValue(container.value, container.type);
            }
        };
        const Type* result = sema::canonical(send.resultType);
        builder_.SetInsertPoint(hit);
        llvm::Value* loaded = loadOwned(found, value);
        releaseContainers();
        if (send.kind == SendKind::containerAt && !sema::isOptional(value)) {
            loaded = makeOptional(builder_.getTrue(), loaded, result);
        }
        hit = builder_.GetInsertBlock();
        builder_.CreateBr(done);
        builder_.SetInsertPoint(miss);
        releaseContainers();
        llvm::Value* fallback = nullptr;
        if (send.kind == SendKind::containerAtIfAbsent) {
            size_t mark = temporaries_.size();
            fallback = emitInlinedBlock(static_cast<const BlockLiteral*>(keyword->arguments[1]), value);
            flushTemporaries(mark);
        }
        else {
            fallback = defaultValue(result);
        }
        miss = builder_.GetInsertBlock();
        bool missReturns = blockTerminated();
        if (!missReturns) {
            builder_.CreateBr(done);
        }
        builder_.SetInsertPoint(done);
        llvm::PHINode* phi = builder_.CreatePHI(llvmType(result), 2);
        phi->addIncoming(loaded, hit);
        if (!missReturns) {
            phi->addIncoming(fallback, miss);
        }
        return phi;
    }
    case SendKind::containerAtPut: {
        if (type->kind == TypeKind::fixedArray) {
            ChangedPlace place = openContainer(receiver);
            llvm::Value* index = fixedIndex(emitAs(keyword->arguments[0], type->key), type);
            llvm::Value* value = emitOwnedAs(keyword->arguments[1], type->inner);
            beginChange(place);
            storeReference(builder_.CreateInBoundsGEP(llvmType(type), place.address, {builder_.getInt64(0), index}), value, type->inner);
            endChange(place, receiver);
            return nullptr;
        }
        ChangedPlace place = openContainer(receiver);
        if (type->kind == TypeKind::array) {
            const Type* indexType = model_.typeOf(keyword->arguments[0]);
            llvm::Value* position = emitAs(keyword->arguments[0], indexType);
            llvm::Value* value = emitOwnedAs(keyword->arguments[1], type->inner);
            beginChange(place);
            // Checked last: the value's code may have made the array shorter.
            llvm::Value* array = builder_.CreateLoad(ptr, place.address);
            noteArrayRead(array);
            llvm::Value* index = checkedIndex(position, indexType, arrayCount(array));
            llvm::Value* element = builder_.CreateInBoundsGEP(llvmType(type->inner), uniqueArrayData(place.address, array, type->inner), {index});
            if (sema::needsCleanup(type->inner)) {
                llvm::Value* old = builder_.CreateLoad(llvmType(type->inner), element, "old");
                noteElementAccess(old, type->inner);
                noteElementAccess(builder_.CreateStore(value, element), type->inner);
                releaseValue(old, type->inner);
            }
            else {
                noteElementAccess(builder_.CreateStore(value, element), type->inner);
            }
            endChange(place, receiver);
            return nullptr;
        }
        llvm::Value* key = spill(emitOwnedAs(keyword->arguments[0], keyType(type)), "key");
        llvm::Value* value = spill(emitOwnedAs(keyword->arguments[1], type->inner), "value");
        beginChange(place);
        builder_.CreateCall(runtimeFunction("bobTableAtPut", voidType, {ptr, ptr, ptr, ptr, ptr}),
                            {place.address, key, value, elementDescriptor(keyType(type)), valueDescriptor(type)});
        endChange(place, receiver);
        return nullptr;
    }
    case SendKind::arrayDetach: {
        ChangedPlace place = openContainer(receiver);
        beginChange(place);
        uniqueArrayData(place.address, builder_.CreateLoad(ptr, place.address), type->inner);
        llvm::Value* array = builder_.CreateLoad(ptr, place.address, "detached");
        builder_.CreateStore(none, place.address);
        endChange(place, receiver);
        return array;
    }
    case SendKind::arrayReattach: {
        ChangedPlace place = openContainer(receiver);
        llvm::Value* array = emitOwnedAs(keyword->arguments[0], type);
        beginChange(place);
        llvm::Value* current = builder_.CreateLoad(ptr, place.address);
        trapIf(builder_.CreateICmpNE(arrayCount(current), builder_.getInt64(0)), abi::TrapReason::changedWhileSorted);
        storeReference(place.address, array, type);
        endChange(place, receiver);
        return nullptr;
    }
    case SendKind::arrayElements: {
        llvm::Value* data = nullptr;
        llvm::Value* count = nullptr;
        if (type->kind == TypeKind::fixedArray) {
            data = emitAddress(receiver);
            count = builder_.getInt64(type->count);
        }
        else {
            llvm::Value* array = emitReadContainer(receiver, type);
            count = arrayCount(array);
            data = builder_.CreateConstGEP1_64(builder_.getInt8Ty(), array, abi::arrayDataOffset);
        }
        llvm::Value* slice = builder_.CreateInsertValue(llvm::UndefValue::get(llvmType(send.resultType)), data, {0});
        return builder_.CreateInsertValue(slice, count, {1});
    }
    case SendKind::arraySwap: {
        if (type->kind == TypeKind::slice) {
            llvm::Value* slice = emitAs(receiver, nullptr);
            llvm::Value* count = builder_.CreateExtractValue(slice, {1});
            llvm::Type* elementType = llvmType(type->inner);
            llvm::Value* places[2];
            for (size_t i = 0; i < 2; ++i) {
                llvm::Value* index = emitAs(keyword->arguments[i], model_.types.int64());
                trapIf(builder_.CreateICmpUGE(index, count), abi::TrapReason::indexOutOfRange);
                places[i] = builder_.CreateInBoundsGEP(elementType, builder_.CreateExtractValue(slice, {0}), {index});
            }
            llvm::Value* first = builder_.CreateLoad(elementType, places[0]);
            llvm::Value* second = builder_.CreateLoad(elementType, places[1]);
            builder_.CreateStore(second, places[0]);
            builder_.CreateStore(first, places[1]);
            return nullptr;
        }
        ChangedPlace place = openContainer(receiver);
        const bool isFixed = type->kind == TypeKind::fixedArray;
        const Type* firstType = isFixed ? type->key : model_.typeOf(keyword->arguments[0]);
        const Type* secondType = isFixed ? type->key : model_.typeOf(keyword->arguments[1]);
        llvm::Value* first = emitAs(keyword->arguments[0], firstType);
        llvm::Value* second = emitAs(keyword->arguments[1], secondType);
        beginChange(place);
        llvm::Type* elementType = llvmType(type->inner);
        llvm::Value* data = place.address;
        if (isFixed) {
            first = fixedIndex(first, type);
            second = fixedIndex(second, type);
        }
        else {
            llvm::Value* array = builder_.CreateLoad(ptr, place.address);
            noteArrayRead(array);
            llvm::Value* count = arrayCount(array);
            first = checkedIndex(first, firstType, count);
            second = checkedIndex(second, secondType, count);
            data = uniqueArrayData(place.address, array, type->inner);
        }
        // The array still holds both, so nothing is retained or released.
        llvm::Value* firstPlace = builder_.CreateInBoundsGEP(elementType, data, {first});
        llvm::Value* secondPlace = builder_.CreateInBoundsGEP(elementType, data, {second});
        llvm::Value* firstElement = builder_.CreateLoad(elementType, firstPlace);
        llvm::Value* secondElement = builder_.CreateLoad(elementType, secondPlace);
        noteElementAccess(firstElement, type->inner);
        noteElementAccess(secondElement, type->inner);
        noteElementAccess(builder_.CreateStore(secondElement, firstPlace), type->inner);
        noteElementAccess(builder_.CreateStore(firstElement, secondPlace), type->inner);
        endChange(place, receiver);
        return nullptr;
    }
    case SendKind::containerIncludes: {
        llvm::Value* container = emitReadContainer(receiver, type, keyword->arguments);
        if (type->kind == TypeKind::array) {
            llvm::Value* element = spill(emitAs(keyword->arguments[0], type->inner), "element");
            llvm::Value* found = builder_.CreateCall(runtimeFunction("bobArrayIncludes", builder_.getInt8Ty(), {ptr, ptr}), {container, element});
            return builder_.CreateICmpNE(found, builder_.getInt8(0));
        }
        llvm::Value* key = spill(emitAs(keyword->arguments[0], keyType(type)), "key");
        llvm::Value* found = builder_.CreateCall(runtimeFunction("bobTableAt", ptr, {ptr, ptr}), {container, key});
        return builder_.CreateICmpNE(found, none);
    }
    case SendKind::containerAdd: {
        ChangedPlace place = openContainer(receiver);
        llvm::Value* element = spill(emitOwnedAs(keyword->arguments[0], type->inner), "element");
        beginChange(place);
        if (type->kind == TypeKind::array) {
            builder_.CreateCall(runtimeFunction("bobArrayPush", voidType, {ptr, ptr, ptr}), {place.address, element, elementDescriptor(type->inner)});
        }
        else {
            builder_.CreateCall(runtimeFunction("bobTableAtPut", voidType, {ptr, ptr, ptr, ptr, ptr}),
                                {place.address, element, none, elementDescriptor(type->inner), none});
        }
        endChange(place, receiver);
        return nullptr;
    }
    case SendKind::containerRemove: {
        ChangedPlace place = openContainer(receiver);
        llvm::Value* key = spill(emitAs(keyword->arguments[0], keyType(type)), "key");
        beginChange(place);
        builder_.CreateCall(runtimeFunction("bobTableRemove", builder_.getInt8Ty(), {ptr, ptr, ptr, ptr}),
                            {place.address, key, elementDescriptor(keyType(type)), valueDescriptor(type)});
        endChange(place, receiver);
        return nullptr;
    }
    case SendKind::arrayFirst:
    case SendKind::arrayLast: {
        llvm::Value* array = emitReadContainer(receiver, type);
        llvm::Value* count = arrayCount(array);
        trapIf(builder_.CreateICmpEQ(count, builder_.getInt64(0)), abi::TrapReason::indexOutOfRange);
        llvm::Value* index = send.kind == SendKind::arrayFirst ? builder_.getInt64(0) : builder_.CreateSub(count, builder_.getInt64(1));
        return loadOwned(arrayElementAddress(array, index, type->inner), type->inner);
    }
    case SendKind::arrayRemoveLast: {
        ChangedPlace place = openContainer(receiver);
        beginChange(place);
        llvm::AllocaInst* out = entryAlloca(llvmType(type->inner), "removed");
        builder_.CreateCall(runtimeFunction("bobArrayRemoveLast", voidType, {ptr, ptr, ptr}), {place.address, out, elementDescriptor(type->inner)});
        endChange(place, receiver);
        return builder_.CreateLoad(llvmType(type->inner), out);
    }
    case SendKind::dictionaryKeys:
        return builder_.CreateCall(runtimeFunction("bobTableKeys", ptr, {ptr}), {emitAs(receiver, type)});
    case SendKind::dictionaryValues:
        return builder_.CreateCall(runtimeFunction("bobTableValues", ptr, {ptr}), {emitAs(receiver, type)});
    case SendKind::inlineDo: {
        auto literal = static_cast<const BlockLiteral*>(keyword->arguments[0]);
        const sema::BlockInfo* info = model_.blockOf(literal);
        std::vector<const sema::LocalInfo*> locals(info->params.begin(), info->params.end());
        inlinedLoopBodies_.insert(&literal->statements);
        emitCollectionLoop(receiver, model_.typeOf(receiver), locals, literal->statements, send.op);
        locateEnd(literal);
        return nullptr;
    }
    default:
        return nullptr;
    }
}

// ---------------------------------------------------------------------------
// iteration

void Generator::emitCollectionLoop(const Node* collection, const Type* type, const std::vector<const sema::LocalInfo*>& locals,
                                   const std::vector<Node*>& body, const std::string& selector)
{
    type = sema::canonical(type);
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    if (sema::isBitSet(type)) {
        llvm::Value* mask = emitAs(collection, type);
        const Type* element = type->inner;
        emitOrdinalLoop(locals[0], element, builder_.getInt64(0), builder_.getInt64(element->enumInfo->members.size() - 1), body, mask);
        return;
    }
    // The loop holds its own reference, so the body may reassign the variable.
    llvm::Value* source = emitOwnedAs(collection, type);
    addTemporary(source, type);

    auto bind = [&](const sema::LocalInfo* local, llvm::Value* owned, const Type* valueType) {
        storeReference(addressOf(local), widen(owned, valueType, local->type), local->type);
    };
    auto bindElement = [&](const sema::LocalInfo* local, llvm::Value* address, const Type* element) {
        llvm::Value* value = builder_.CreateLoad(llvmType(element), address);
        // A block may outlive the loop.
        if (!local->captured) {
            borrowedLocals_.insert(local);
            builder_.CreateStore(widen(value, element, local->type), addressOf(local));
            return;
        }
        retainValue(value, element);
        bind(local, value, element);
    };

    llvm::BasicBlock* condition = llvm::BasicBlock::Create(context_, "loop.cond", function_);
    llvm::BasicBlock* bodyBlock = llvm::BasicBlock::Create(context_, "loop.body", function_);
    // A string's position moves past the element as it's read, so `continue` tests again.
    llvm::BasicBlock* step = sema::isStringView(type) ? condition : llvm::BasicBlock::Create(context_, "loop.step", function_);
    llvm::BasicBlock* exit = llvm::BasicBlock::Create(context_, "loop.end", function_);
    placeHere({builder_.GetInsertBlock(), step});
    llvm::AllocaInst* position = entryAlloca(i64, "position");
    llvm::Value* limit = nullptr;
    std::function<void()> advance;

    if (sema::isStringView(type)) {
        // The string stays in one stack slot for the whole loop: an inline one's bytes are there.
        llvm::Value* sourceRef = stringRef(source);
        llvm::Value* bytes = type->count == 0 ? stringBytesPointer(source) : nullptr;
        limit = stringCount(source);
        builder_.CreateStore(builder_.getInt64(0), position);
        builder_.CreateBr(condition);
        builder_.SetInsertPoint(condition);
        builder_.CreateCondBr(builder_.CreateICmpSLT(builder_.CreateLoad(i64, position), limit), bodyBlock, exit);
        builder_.SetInsertPoint(bodyBlock);
        llvm::Value* at = builder_.CreateLoad(i64, position);
        if (type->count == 0) {
            // In range by the loop test, so no check here.
            bind(locals[0], stringByte(bytes, at), type->inner);
            builder_.CreateStore(builder_.CreateAdd(at, builder_.getInt64(1)), position);
        }
        else if (type->count == 1) {
            bind(locals[0], builder_.CreateCall(runtimeFunction("bobStringDecodeAt", builder_.getInt32Ty(), {ptr, ptr}), {sourceRef, position}), type->inner);
        }
        else {
            llvm::Value* end = builder_.CreateCall(runtimeFunction("bobStringNextGrapheme", i64, {ptr, i64}), {sourceRef, at});
            bind(locals[0], callStringResult("bobStringSlice", {ptr, i64, i64}, {sourceRef, at, end}), type->inner);
            builder_.CreateStore(end, position);
        }
    }
    else if (type->kind == TypeKind::array || type->kind == TypeKind::fixedArray) {
        llvm::Value* base = source;
        if (type->kind == TypeKind::fixedArray) {
            base = spill(source, "fixed");
            limit = builder_.getInt64(type->count);
        }
        else {
            limit = arrayCount(source);
        }
        builder_.CreateStore(builder_.getInt64(0), position);
        builder_.CreateBr(condition);
        builder_.SetInsertPoint(condition);
        builder_.CreateCondBr(builder_.CreateICmpULT(builder_.CreateLoad(i64, position), limit), bodyBlock, exit);
        builder_.SetInsertPoint(bodyBlock);
        llvm::Value* at = builder_.CreateLoad(i64, position);
        llvm::Value* address = type->kind == TypeKind::fixedArray ? builder_.CreateInBoundsGEP(llvmType(type), base, {builder_.getInt64(0), at})
                                                                   : arrayElementAddress(base, at, type->inner);
        bindElement(locals[0], address, type->inner);
        advance = [&] { builder_.CreateStore(builder_.CreateAdd(builder_.CreateLoad(i64, position), builder_.getInt64(1)), position); };
    }
    else if (type->kind == TypeKind::slice) {
        llvm::Value* base = builder_.CreateExtractValue(source, {0}, "slice.base");
        limit = builder_.CreateExtractValue(source, {1}, "slice.count");
        builder_.CreateStore(builder_.getInt64(0), position);
        builder_.CreateBr(condition);
        builder_.SetInsertPoint(condition);
        builder_.CreateCondBr(builder_.CreateICmpULT(builder_.CreateLoad(i64, position), limit), bodyBlock, exit);
        builder_.SetInsertPoint(bodyBlock);
        llvm::Value* address = builder_.CreateInBoundsGEP(llvmType(type->inner), base, {builder_.CreateLoad(i64, position)});
        bind(locals[0], builder_.CreateLoad(llvmType(type->inner), address), type->inner);
        advance = [&] { builder_.CreateStore(builder_.CreateAdd(builder_.CreateLoad(i64, position), builder_.getInt64(1)), position); };
    }
    else {
        // Tables: visit occupied entries in storage order.
        llvm::Function* next = runtimeFunction("bobTableNext", i64, {ptr, i64});
        builder_.CreateStore(builder_.CreateCall(next, {source, builder_.getInt64(0)}), position);
        builder_.CreateBr(condition);
        builder_.SetInsertPoint(condition);
        builder_.CreateCondBr(builder_.CreateICmpSGE(builder_.CreateLoad(i64, position), builder_.getInt64(0)), bodyBlock, exit);
        builder_.SetInsertPoint(bodyBlock);
        llvm::Value* at = builder_.CreateLoad(i64, position);
        bool isSet = type->kind == TypeKind::set;
        const Type* key = isSet ? type->inner : type->key;
        llvm::Value* keyAddress = builder_.CreateCall(runtimeFunction("bobTableKeyAt", ptr, {ptr, i64}), {source, at});
        if (isSet || selector == "keysDo:") {
            bindElement(locals[0], keyAddress, key);
        }
        else {
            llvm::Value* valueAddress = builder_.CreateCall(runtimeFunction("bobTableValueAt", ptr, {ptr, i64}), {source, at});
            if (selector == "keysAndValuesDo:") {
                bindElement(locals[0], keyAddress, key);
                bindElement(locals[1], valueAddress, type->inner);
            }
            else {
                bindElement(locals[0], valueAddress, type->inner);
            }
        }
        advance = [&, next] {
            llvm::Value* current = builder_.CreateLoad(i64, position);
            builder_.CreateStore(builder_.CreateCall(next, {source, builder_.CreateAdd(current, builder_.getInt64(1))}), position);
        };
    }

    if (const ForStmt* pattern = loopPattern_) {
        loopPattern_ = nullptr;
        llvm::Value* tuple = builder_.CreateLoad(llvmType(locals[0]->type), addressOf(locals[0]));
        bindPattern(pattern->pattern, tuple, locals[0]->type, false);
    }
    pushLoop(exit, step);
    size_t mark = temporaries_.size();
    emitLoopBody(body);
    flushTemporaries(mark);
    loops_.pop_back();
    leaveBody(step, body);
    if (step != condition) {
        builder_.SetInsertPoint(step);
        advance();
        builder_.CreateBr(condition);
    }
    builder_.SetInsertPoint(exit);
}

}
