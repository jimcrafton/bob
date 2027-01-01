// Phase 5 values: optionals, enums, subranges, enum sets, and reference
// counting of values that hold managed pointers.

#include "codegenInternal.h"

#include <llvm/Analysis/ConstantFolding.h>

#include <algorithm>

namespace bob::codegen::detail {

llvm::Function* Generator::runtimeFunction(const char* name, llvm::Type* result, std::vector<llvm::Type*> params)
{
    if (llvm::Function* existing = module_->getFunction(name)) {
        return existing;
    }
    return llvm::Function::Create(llvm::FunctionType::get(result, params, false), llvm::GlobalValue::ExternalLinkage, name, module_.get());
}

uint64_t Generator::sizeOf(const Type* type)
{
    return module_->getDataLayout().getTypeAllocSize(llvmType(type));
}

llvm::Constant* Generator::defaultValue(const Type* type)
{
    type = sema::canonical(type);
    llvm::Type* llvm = llvmType(type);
    switch (type->kind) {
    case TypeKind::enumType:
        return llvm::ConstantInt::get(llvm, type->enumInfo->members.front().value);
    case TypeKind::subrange:
        if (sema::isEnum(type->inner)) {
            return llvm::ConstantInt::get(llvm, type->enumInfo->members[static_cast<size_t>(type->low)].value);
        }
        return llvm::ConstantInt::get(llvm, static_cast<uint64_t>(type->low), type->isSigned);
    case TypeKind::record: {
        auto structure = llvm::cast<llvm::StructType>(llvm);
        if (type->record->isUnion) {
            return llvm::Constant::getNullValue(structure);
        }
        std::vector<llvm::Constant*> fields;
        for (llvm::Type* element : structure->elements()) {
            fields.push_back(llvm::Constant::getNullValue(element));
        }
        for (const sema::FieldInfo& field : type->record->fields) {
            fields[recordSlot(type->record, field.index)] = defaultValue(field.type);
        }
        return llvm::ConstantStruct::get(structure, fields);
    }
    case TypeKind::fixedArray:
        return llvm::ConstantArray::get(llvm::cast<llvm::ArrayType>(llvm),
                                        std::vector<llvm::Constant*>(type->count, defaultValue(type->inner)));
    case TypeKind::payloadEnum: {
        // The first member (tag 0) with its payload's default, reinterpreted as the payload area.
        const sema::EnumMemberInfo& first = type->enumInfo->members.front();
        if (first.payload == nullptr || first.payload->kind == TypeKind::error) {
            return llvm::Constant::getNullValue(llvm);
        }
        llvm::Constant* payload = defaultValue(first.payload);
        if (payload->isNullValue()) {
            return llvm::Constant::getNullValue(llvm);
        }
        auto structure = llvm::cast<llvm::StructType>(llvm);
        auto area = llvm::cast<llvm::ArrayType>(structure->getElementType(1));
        const llvm::DataLayout& data = module_->getDataLayout();
        uint64_t padding = data.getTypeAllocSize(area) - data.getTypeAllocSize(payload->getType());
        llvm::Constant* padded = llvm::ConstantStruct::getAnon(
            {payload, llvm::Constant::getNullValue(llvm::ArrayType::get(builder_.getInt8Ty(), padding))}, true);
        // LLVM reinterprets a constant only as a scalar, so the area is read one unit at a time.
        llvm::Type* unit = area->getElementType();
        uint64_t unitSize = data.getTypeAllocSize(unit);
        std::vector<llvm::Constant*> units;
        for (uint64_t i = 0; i < area->getNumElements(); ++i) {
            llvm::Constant* bits = llvm::ConstantFoldLoadFromConst(padded, unit, llvm::APInt(64, i * unitSize), data);
            units.push_back(bits != nullptr ? bits : llvm::Constant::getNullValue(unit));
        }
        return llvm::ConstantStruct::get(structure, {llvm::ConstantInt::get(structure->getElementType(0), 0), llvm::ConstantArray::get(area, units)});
    }
    default:
        return llvm::Constant::getNullValue(llvm);
    }
}

// ---------------------------------------------------------------------------
// reference counting of values

void Generator::addTemporary(llvm::Value* value, const Type* type)
{
    temporaries_.push_back({value, type});
}

namespace {

bool holdsContainer(const Type* type)
{
    type = sema::canonical(type);
    if (type == nullptr) {
        return false;
    }
    if (sema::isOptional(type) || type->kind == TypeKind::fixedArray) {
        return holdsContainer(type->inner);
    }
    if (type->kind == TypeKind::record) {
        return std::any_of(type->record->fields.begin(), type->record->fields.end(), [](const sema::FieldInfo& field) { return holdsContainer(field.type); });
    }
    return sema::isDynamicContainer(type) && !sema::isBitSet(type);
}

// A pointer or slice may point into what the send that answered it was given.
// `seen`: a type may hold itself through a container.
bool holdsPointer(const Type* type, std::vector<const Type*>& seen)
{
    type = sema::canonical(type);
    if (type == nullptr || std::find(seen.begin(), seen.end(), type) != seen.end()) {
        return false;
    }
    if (sema::isPointer(type) || sema::isSlice(type) || sema::isOpaque(type)) {
        return true;
    }
    seen.push_back(type);
    if (type->kind == TypeKind::record) {
        return std::any_of(type->record->fields.begin(), type->record->fields.end(),
                           [&](const sema::FieldInfo& field) { return holdsPointer(field.type, seen); });
    }
    if (sema::isPayloadEnum(type)) {
        return std::any_of(type->enumInfo->members.begin(), type->enumInfo->members.end(),
                           [&](const sema::EnumMemberInfo& member) { return holdsPointer(member.payload, seen); });
    }
    const bool hasElements = sema::isOptional(type) || type->kind == TypeKind::fixedArray || sema::isDynamicContainer(type);
    return hasElements && (holdsPointer(type->inner, seen) || holdsPointer(type->key, seen));
}

}

std::vector<Generator::Temporary> Generator::takeContainers(size_t mark)
{
    auto first = std::stable_partition(temporaries_.begin() + static_cast<std::ptrdiff_t>(mark), temporaries_.end(),
                                       [](const Temporary& temporary) { return !holdsContainer(temporary.type); });
    std::vector<Temporary> containers(first, temporaries_.end());
    temporaries_.erase(first, temporaries_.end());
    return containers;
}

// A finished send needs its containers no more, and a reference kept until the statement ends
// would make a change later in it copy them (`items at: i put: (items at: j)`).
void Generator::releaseContainersOf(const Node* send, size_t mark)
{
    if (blockTerminated() || temporaries_.size() <= mark) {
        return;
    }
    std::vector<const Type*> seen;
    if (holdsPointer(model_.typeOf(send), seen)) {
        return;
    }
    for (const Temporary& container : takeContainers(mark)) {
        releaseValue(container.value, container.type);
    }
}

bool Generator::canBorrow(const Node* read) const
{
    if (model_.sendOf(read) != nullptr || heldReceivers_.count(read) != 0 || model_.compileTimeNodes.count(read->id) != 0 ||
        model_.constantRefs.count(read->id) != 0) {
        return false;
    }
    if (read->kind == NodeKind::identifier || read->kind == NodeKind::selfExpr) {
        if (auto field = model_.selfFieldRefs.find(read->id); field != model_.selfFieldRefs.end()) {
            return field->second->ownership == sema::Ownership::strong && !field->second->isAtomic;
        }
        const sema::LocalInfo* local = model_.localOf(read);
        return local != nullptr && local->ownership == sema::Ownership::strong;
    }
    auto access = nodeCast<FieldAccess>(read);
    if (access == nullptr || model_.selfFieldRefs.count(access->id) != 0) {
        return false;
    }
    const sema::FieldInfo* field = model_.fieldOf(access);
    return field != nullptr && field->ownership == sema::Ownership::strong && !field->isAtomic &&
           (sema::isClass(model_.typeOf(access->receiver)) || canBorrow(access->receiver));
}

// Whether evaluating it can't store anywhere or let go of anything: reads and arithmetic only.
bool Generator::changesNothing(const Node* node) const
{
    if (node == nullptr || isTypeNode(node) || model_.compileTimeNodes.count(node->id) != 0) {
        return true;
    }
    const sema::SendInfo* send = model_.sendOf(node);
    switch (node->kind) {
    case NodeKind::integerLiteral:
    case NodeKind::realLiteral:
    case NodeKind::boolLiteral:
    case NodeKind::charLiteral:
    case NodeKind::stringLiteral:
        return true;
    case NodeKind::identifier:
    case NodeKind::selfExpr:
        return send == nullptr;
    case NodeKind::fieldAccess:
    case NodeKind::attributedExpr:
        break;
    case NodeKind::unarySend:
    case NodeKind::binarySend:
    case NodeKind::keywordSend:
        if (send == nullptr || send->answers != nullptr || model_.failureOf(node) != nullptr) {
            return false;
        }
        switch (send->kind) {
        case SendKind::arithmetic:
        case SendKind::wrapArithmetic:
        case SendKind::saturateArithmetic:
        case SendKind::bitwise:
        case SendKind::shift:
        case SendKind::comparison:
        case SendKind::logicalAnd:
        case SendKind::logicalOr:
        case SendKind::negate:
        case SendKind::absolute:
        case SendKind::conversion:
        case SendKind::minimum:
        case SendKind::maximum:
        case SendKind::constant:
        case SendKind::constantValue:
        case SendKind::enumValue:
        case SendKind::enumOrdinal:
        case SendKind::charValue:
        case SendKind::containerCount:
        case SendKind::containerIsEmpty:
        case SendKind::containerAt:
        case SendKind::arrayFirst:
        case SendKind::arrayLast:
        case SendKind::sliceCount:
        case SendKind::sliceIsEmpty:
        case SendKind::sliceAt:
            break;
        default:
            return false;
        }
        break;
    default:
        return false;
    }
    const ChildList children = childrenOf(node);
    return std::all_of(children.begin(), children.end(), [&](const ChildRef& child) { return changesNothing(child.node); });
}

llvm::Value* Generator::emitReadContainer(const Node* receiver, const Type* type, const std::vector<Node*>& arguments)
{
    if (!canBorrow(receiver) || !std::all_of(arguments.begin(), arguments.end(), [&](const Node* argument) { return changesNothing(argument); })) {
        return emitAs(receiver, type);
    }
    borrowedReads_.insert(receiver);
    llvm::Value* value = emitAs(receiver, type);
    borrowedReads_.erase(receiver);
    return value;
}

void Generator::noteStringCount(llvm::CallInst* call)
{
    if (shared_.optimized) {
        call->setMetadata(stringCountKind, llvm::MDNode::get(context_, {}));
    }
}

void Generator::retainValue(llvm::Value* value, const Type* type)
{
    type = sema::canonical(type);
    if (value == nullptr || borrowing() || !sema::needsCleanup(type) || llvm::isa<llvm::ConstantPointerNull>(value) ||
        llvm::isa<llvm::ConstantAggregateZero>(value)) {
        return;
    }
    if (sema::isString(type) || sema::isStringView(type)) {
        // A literal is inline or immortal; otherwise only a heap buffer is counted.
        if (!llvm::isa<llvm::Constant>(value)) {
            noteStringCount(builder_.CreateCall(retainFunction_, {stringObject(value)}));
        }
        return;
    }
    if (sema::isManaged(type)) {
        builder_.CreateCall(retainFunction_, {value});
        return;
    }
    if (sema::isBlock(type)) {
        builder_.CreateCall(retainFunction_, {builder_.CreateExtractValue(value, {1}, "block.env")});
        return;
    }
    if (sema::isOptional(type)) {
        // An absent optional holds a zero value, which is safe to retain.
        retainValue(builder_.CreateExtractValue(value, {1}), type->inner);
        return;
    }
    builder_.CreateCall(elementCallback(type, true), {spill(value, "retain.tmp")});
}

void Generator::releaseValue(llvm::Value* value, const Type* type)
{
    type = sema::canonical(type);
    if (value == nullptr || borrowing() || !sema::needsCleanup(type) || llvm::isa<llvm::ConstantPointerNull>(value) ||
        llvm::isa<llvm::ConstantAggregateZero>(value)) {
        return;
    }
    if (sema::isString(type) || sema::isStringView(type)) {
        if (!llvm::isa<llvm::Constant>(value)) {
            noteStringCount(builder_.CreateCall(releaseFunction_, {stringObject(value)}));
        }
        return;
    }
    if (sema::isManaged(type)) {
        builder_.CreateCall(releaseFunction_, {value});
        return;
    }
    if (sema::isBlock(type)) {
        builder_.CreateCall(releaseFunction_, {builder_.CreateExtractValue(value, {1}, "block.env")});
        return;
    }
    if (sema::isOptional(type)) {
        releaseValue(builder_.CreateExtractValue(value, {1}), type->inner);
        return;
    }
    builder_.CreateCall(elementCallback(type, false), {spill(value, "release.tmp")});
}

llvm::Value* Generator::spill(llvm::Value* value, const std::string& name)
{
    llvm::AllocaInst* slot = entryAlloca(value->getType(), name);
    builder_.CreateStore(value, slot);
    return slot;
}

// `void callback(ptr element)`: retains or releases the value of `type` stored there.
llvm::Function* Generator::elementCallback(const Type* type, bool retain)
{
    type = sema::canonical(type);
    auto& cache = retain ? retainCallbacks_ : releaseCallbacks_;
    auto it = cache.find(type);
    if (it != cache.end()) {
        return it->second;
    }
    auto* function = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {builder_.getPtrTy()}, false),
                                            llvm::GlobalValue::InternalLinkage,
                                            std::string("bob.") + (retain ? "retain." : "release.") + std::to_string(cache.size()), module_.get());
    cache[type] = function;

    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    function_ = function;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    llvm::Value* address = function->getArg(0);
    auto visit = [&](llvm::Value* value, const Type* inner) {
        if (retain) {
            retainValue(value, inner);
        }
        else {
            releaseValue(value, inner);
        }
    };
    if (type->kind == TypeKind::fixedArray) {
        llvm::Type* element = llvmType(type->inner);
        llvm::BasicBlock* loop = llvm::BasicBlock::Create(context_, "loop", function);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "done", function);
        llvm::BasicBlock* entry = builder_.GetInsertBlock();
        builder_.CreateBr(loop);
        builder_.SetInsertPoint(loop);
        llvm::PHINode* index = builder_.CreatePHI(builder_.getInt64Ty(), 2);
        index->addIncoming(builder_.getInt64(0), entry);
        llvm::Value* at = builder_.CreateGEP(element, address, {index});
        visit(builder_.CreateLoad(element, at), type->inner);
        llvm::Value* next = builder_.CreateAdd(index, builder_.getInt64(1));
        index->addIncoming(next, builder_.GetInsertBlock());
        builder_.CreateCondBr(builder_.CreateICmpEQ(next, builder_.getInt64(type->count)), done, loop);
        builder_.SetInsertPoint(done);
    }
    else if (type->kind == TypeKind::payloadEnum) {
        // Only the live member's payload is a value of its type, so each is visited under its tag.
        auto layout = llvm::cast<llvm::StructType>(llvmType(type));
        llvm::Value* tag = builder_.CreateLoad(layout->getElementType(0), builder_.CreateStructGEP(layout, address, 0));
        llvm::Value* payloadAddress = builder_.CreateStructGEP(layout, address, 1);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "done", function);
        llvm::SwitchInst* dispatch = builder_.CreateSwitch(tag, done);
        for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
            if (member.payload == nullptr || !sema::needsCleanup(member.payload)) {
                continue;
            }
            llvm::BasicBlock* each = llvm::BasicBlock::Create(context_, member.name, function);
            dispatch->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(tag->getType(), member.ordinal)), each);
            builder_.SetInsertPoint(each);
            visit(builder_.CreateLoad(llvmType(member.payload), payloadAddress), member.payload);
            builder_.CreateBr(done);
        }
        builder_.SetInsertPoint(done);
    }
    else if (sema::isTuple(type)) {
        llvm::StructType* layout = structType(type->record);
        for (const sema::FieldInfo& field : type->record->fields) {
            if (sema::needsCleanup(field.type)) {
                visit(builder_.CreateLoad(llvmType(field.type), builder_.CreateStructGEP(layout, address, recordSlot(type->record, field.index))),
                      field.type);
            }
        }
    }
    else {
        visit(builder_.CreateLoad(llvmType(type), address), type);
    }
    builder_.CreateRetVoid();
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

llvm::Value* Generator::payloadEnumTag(llvm::Value* value)
{
    return builder_.CreateExtractValue(value, {0}, "tag");
}

llvm::Value* Generator::valuesEqual(llvm::Value* left, llvm::Value* right, const Type* type)
{
    type = sema::decay(sema::canonical(type));
    if (sema::isPayloadEnum(type)) {
        return builder_.CreateCall(payloadEnumEquals(type), {spill(left, "equals.left"), spill(right, "equals.right")});
    }
    if (sema::isTuple(type)) {
        return builder_.CreateCall(tupleEquals(type), {spill(left, "equals.left"), spill(right, "equals.right")});
    }
    if (sema::isString(type)) {
        llvm::Value* same = builder_.CreateCall(runtimeFunction("bobStringEquals", builder_.getInt8Ty(),{builder_.getPtrTy(), builder_.getPtrTy()}),
                                                {stringRef(left), stringRef(right)});
        return builder_.CreateICmpNE(same, builder_.getInt8(0));
    }
    if (sema::isValueOptional(type)) {
        // Equal when both are absent, or both present with equal values; a value is compared only when present.
        llvm::Value* leftPresent = builder_.CreateExtractValue(left, {0});
        llvm::Value* rightPresent = builder_.CreateExtractValue(right, {0});
        llvm::Value* samePresence = builder_.CreateICmpEQ(leftPresent, rightPresent);
        llvm::BasicBlock* start = builder_.GetInsertBlock();
        llvm::BasicBlock* both = llvm::BasicBlock::Create(context_, "equals.both", function_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "equals.done", function_);
        builder_.CreateCondBr(builder_.CreateAnd(leftPresent, rightPresent), both, done);
        builder_.SetInsertPoint(both);
        llvm::Value* inner = valuesEqual(builder_.CreateExtractValue(left, {1}), builder_.CreateExtractValue(right, {1}), type->inner);
        llvm::BasicBlock* bothEnd = builder_.GetInsertBlock();
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
        llvm::PHINode* result = builder_.CreatePHI(builder_.getInt1Ty(), 2);
        result->addIncoming(samePresence, start);
        result->addIncoming(inner, bothEnd);
        return result;
    }
    if (sema::isReal(type)) {
        return builder_.CreateFCmpOEQ(left, right);
    }
    return builder_.CreateICmpEQ(left, right);
}

llvm::Function* Generator::payloadEnumEquals(const Type* type)
{
    type = sema::canonical(type);
    llvm::Function*& function = equalsFunctions_[type];
    if (function != nullptr) {
        return function;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    function = llvm::Function::Create(llvm::FunctionType::get(builder_.getInt1Ty(), {ptr, ptr}, false), llvm::GlobalValue::InternalLinkage,
                                      "bob.equals." + std::to_string(equalsFunctions_.size()), module_.get());
    // The runtime calls it as a C `bool`.
    function->addRetAttr(llvm::Attribute::ZExt);
    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    function_ = function;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    auto layout = llvm::cast<llvm::StructType>(llvmType(type));
    llvm::Value* left = function->getArg(0);
    llvm::Value* right = function->getArg(1);
    llvm::Type* tagType = layout->getElementType(0);
    llvm::Value* tag = builder_.CreateLoad(tagType, builder_.CreateStructGEP(layout, left, 0));
    llvm::Value* otherTag = builder_.CreateLoad(tagType, builder_.CreateStructGEP(layout, right, 0));
    llvm::BasicBlock* differ = llvm::BasicBlock::Create(context_, "differ", function);
    llvm::BasicBlock* same = llvm::BasicBlock::Create(context_, "same", function);
    llvm::BasicBlock* match = llvm::BasicBlock::Create(context_, "match", function);
    builder_.CreateCondBr(builder_.CreateICmpEQ(tag, otherTag), match, differ);
    builder_.SetInsertPoint(differ);
    builder_.CreateRet(builder_.getFalse());
    builder_.SetInsertPoint(same);
    builder_.CreateRet(builder_.getTrue());
    builder_.SetInsertPoint(match);
    llvm::SwitchInst* dispatch = builder_.CreateSwitch(tag, same);
    for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
        if (member.payload == nullptr) {
            continue;
        }
        llvm::BasicBlock* each = llvm::BasicBlock::Create(context_, member.name, function);
        dispatch->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(tagType, member.ordinal)), each);
        builder_.SetInsertPoint(each);
        llvm::Type* payloadType = llvmType(member.payload);
        llvm::Value* a = builder_.CreateLoad(payloadType, builder_.CreateStructGEP(layout, left, 1));
        llvm::Value* b = builder_.CreateLoad(payloadType, builder_.CreateStructGEP(layout, right, 1));
        builder_.CreateRet(valuesEqual(a, b, member.payload));
    }
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

// Equal values hash alike, also what `=` widens first: strings by contents, numbers as 64 bits, -0 as 0, an optional as
// its value, only the live payload.
llvm::Value* Generator::valueHash(llvm::Value* value, const Type* type)
{
    type = sema::decay(sema::canonical(type));
    llvm::Type* i64 = builder_.getInt64Ty();
    if (sema::isPayloadEnum(type)) {
        return builder_.CreateCall(payloadEnumHash(type), {spill(value, "hash.value")});
    }
    if (sema::isTuple(type)) {
        return builder_.CreateCall(tupleHash(type), {spill(value, "hash.value")});
    }
    if (sema::isString(type)) {
        return builder_.CreateCall(runtimeFunction("bobStringHash", i64, {builder_.getPtrTy()}), {stringRef(value)});
    }
    if (sema::isValueOptional(type)) {
        llvm::Value* present = builder_.CreateExtractValue(value, {0});
        // Seeded, or a known value would share it, once for every optional in a key.
        llvm::Value* nil = hashWord(builder_.getInt64(0xC4CEB9FE1A85EC53ull));
        llvm::BasicBlock* start = builder_.GetInsertBlock();
        llvm::BasicBlock* some = llvm::BasicBlock::Create(context_, "hash.some", function_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "hash.done", function_);
        builder_.CreateCondBr(present, some, done);
        builder_.SetInsertPoint(some);
        llvm::Value* inner = valueHash(builder_.CreateExtractValue(value, {1}), type->inner);
        llvm::BasicBlock* someEnd = builder_.GetInsertBlock();
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
        llvm::PHINode* result = builder_.CreatePHI(i64, 2);
        result->addIncoming(nil, start);
        result->addIncoming(inner, someEnd);
        return result;
    }
    if (sema::isReal(type)) {
        value = builder_.CreateFPExt(value, builder_.getDoubleTy());
        llvm::Value* zero = llvm::ConstantFP::get(value->getType(), 0.0);
        llvm::Value* normal = builder_.CreateSelect(builder_.CreateFCmpOEQ(value, zero), zero, value);
        return builder_.CreateBitCast(normal, i64);
    }
    if (value->getType()->isPointerTy()) {
        return builder_.CreatePtrToInt(value, i64);
    }
    return sema::isInteger(type) && type->isSigned ? builder_.CreateSExtOrTrunc(value, i64) : builder_.CreateZExtOrTrunc(value, i64);
}

llvm::Value* Generator::hashWord(llvm::Value* word)
{
    llvm::Type* i64 = builder_.getInt64Ty();
    return builder_.CreateCall(runtimeFunction("bobHashWord", i64, {i64}), {word});
}

llvm::Value* Generator::combineHash(llvm::Value* hash, llvm::Value* value)
{
    llvm::Type* i64 = builder_.getInt64Ty();
    return builder_.CreateCall(runtimeFunction("bobHashCombine", i64, {i64, i64}), {hash, value});
}

llvm::Function* Generator::payloadEnumHash(const Type* type)
{
    type = sema::canonical(type);
    llvm::Function*& function = hashFunctions_[type];
    if (function != nullptr) {
        return function;
    }
    llvm::Type* i64 = builder_.getInt64Ty();
    function = llvm::Function::Create(llvm::FunctionType::get(i64, {builder_.getPtrTy()}, false), llvm::GlobalValue::InternalLinkage,
                                      "bob.hash." + std::to_string(hashFunctions_.size()), module_.get());
    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    function_ = function;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    auto layout = llvm::cast<llvm::StructType>(llvmType(type));
    llvm::Value* address = function->getArg(0);
    llvm::Type* tagType = layout->getElementType(0);
    llvm::Value* tag = builder_.CreateLoad(tagType, builder_.CreateStructGEP(layout, address, 0));
    llvm::Value* tagHash = builder_.CreateZExt(tag, i64);
    llvm::BasicBlock* bare = llvm::BasicBlock::Create(context_, "bare", function);
    llvm::SwitchInst* dispatch = builder_.CreateSwitch(tag, bare);
    builder_.SetInsertPoint(bare);
    builder_.CreateRet(tagHash);
    for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
        if (member.payload == nullptr) {
            continue;
        }
        llvm::BasicBlock* each = llvm::BasicBlock::Create(context_, member.name, function);
        dispatch->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(tagType, member.ordinal)), each);
        builder_.SetInsertPoint(each);
        llvm::Value* payload = builder_.CreateLoad(llvmType(member.payload), builder_.CreateStructGEP(layout, address, 1));
        builder_.CreateRet(combineHash(tagHash, valueHash(payload, member.payload)));
    }
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

llvm::Function* Generator::payloadEnumPrint(const Type* type)
{
    type = sema::canonical(type);
    llvm::Function*& function = printFunctions_[type];
    if (function != nullptr) {
        return function;
    }
    function = llvm::Function::Create(llvm::FunctionType::get(stringType(), {builder_.getPtrTy()}, false), llvm::GlobalValue::InternalLinkage,
                                      "bob.print." + std::to_string(printFunctions_.size()), module_.get());
    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    function_ = function;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    auto layout = llvm::cast<llvm::StructType>(llvmType(type));
    llvm::Value* address = function->getArg(0);
    llvm::Type* tagType = layout->getElementType(0);
    llvm::Value* tag = builder_.CreateLoad(tagType, builder_.CreateStructGEP(layout, address, 0));
    const sema::EnumInfo* info = type->enumInfo;
    llvm::BasicBlock* invalid = llvm::BasicBlock::Create(context_, "invalid", function);
    llvm::SwitchInst* dispatch = builder_.CreateSwitch(tag, invalid);
    builder_.SetInsertPoint(invalid);
    builder_.CreateUnreachable();
    for (const sema::EnumMemberInfo& member : info->members) {
        llvm::BasicBlock* each = llvm::BasicBlock::Create(context_, member.name, function);
        dispatch->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(tagType, member.ordinal)), each);
        builder_.SetInsertPoint(each);
        std::string prefix = info->name + " " + member.name;
        if (member.payload == nullptr) {
            builder_.CreateRet(stringLiteral(prefix));
            continue;
        }
        // Source form: strings and chars quoted, enum members qualified, nested payload enums parenthesised.
        const Type* payload = sema::decay(sema::canonical(member.payload));
        prefix += ": ";
        std::string suffix;
        if (sema::isString(payload)) {
            prefix += "\"";
            suffix = "\"";
        }
        else if (payload->kind == TypeKind::character) {
            prefix += "'";
            suffix = "'";
        }
        else if (sema::isEnum(payload)) {
            prefix += payload->enumInfo->name + " ";
        }
        else if (sema::isPayloadEnum(payload)) {
            prefix += "(";
            suffix = ")";
        }
        llvm::Value* text = printString(builder_.CreateLoad(llvmType(member.payload), builder_.CreateStructGEP(layout, address, 1)), member.payload);
        auto* arrayType = llvm::ArrayType::get(stringType(), suffix.empty() ? 2 : 3);
        llvm::AllocaInst* parts = entryAlloca(arrayType, "parts");
        builder_.CreateStore(stringLiteral(prefix), builder_.CreateConstInBoundsGEP2_32(arrayType, parts, 0, 0));
        builder_.CreateStore(text, builder_.CreateConstInBoundsGEP2_32(arrayType, parts, 0, 1));
        if (!suffix.empty()) {
            builder_.CreateStore(stringLiteral(suffix), builder_.CreateConstInBoundsGEP2_32(arrayType, parts, 0, 2));
        }
        llvm::Value* result = callStringResult("bobStringConcatN", {builder_.getPtrTy(), builder_.getInt64Ty()},
                                               {parts, builder_.getInt64(arrayType->getNumElements())});
        releaseValue(text, model_.types.string());
        builder_.CreateRet(result);
    }
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

llvm::Constant* Generator::elementDescriptor(const Type* type)
{
    type = sema::canonical(type);
    auto it = descriptors_.find(type);
    if (it != descriptors_.end()) {
        return it->second;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::StructType* layout =
        llvm::StructType::get(context_, {builder_.getInt64Ty(), ptr, ptr, builder_.getInt32Ty(), builder_.getInt32Ty(), ptr, ptr});
    bool managed = sema::needsCleanup(type);
    llvm::Constant* none = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    llvm::Constant* retain = managed ? static_cast<llvm::Constant*>(elementCallback(type, true)) : none;
    llvm::Constant* release = managed ? static_cast<llvm::Constant*>(elementCallback(type, false)) : none;
    // A payload enum's unused payload bytes are undefined and its strings compare by contents, so it brings its own `=` and hash.
    // A tuple's padding is undefined too.
    bool tuple = sema::isTuple(type);
    bool custom = (sema::isPayloadEnum(type) || tuple) && sema::payloadComparable(type);
    llvm::Constant* equals = !custom ? none : tuple ? static_cast<llvm::Constant*>(tupleEquals(type)) : payloadEnumEquals(type);
    llvm::Constant* hash = !custom ? none : tuple ? static_cast<llvm::Constant*>(tupleHash(type)) : payloadEnumHash(type);
    uint32_t kind = sema::isString(type) ? 1 : custom ? 2 : 0;
    llvm::Constant* value = llvm::ConstantStruct::get(
        layout, {builder_.getInt64(sizeOf(type)), retain, release, builder_.getInt32(kind), builder_.getInt32(0), equals, hash});
    auto global = new llvm::GlobalVariable(*module_, layout, true, llvm::GlobalValue::PrivateLinkage, value,
                                           "bob.element." + std::to_string(descriptors_.size()));
    descriptors_[type] = global;
    return global;
}

// ---------------------------------------------------------------------------
// optionals

llvm::Value* Generator::optionalPresent(llvm::Value* value, const Type* type)
{
    if (sema::isWordOptional(type)) {
        return builder_.CreateICmpNE(value, llvm::ConstantPointerNull::get(builder_.getPtrTy()));
    }
    return builder_.CreateExtractValue(value, {0});
}

llvm::Value* Generator::optionalValue(llvm::Value* value, const Type* type)
{
    return sema::isWordOptional(type) ? value : builder_.CreateExtractValue(value, {1});
}

llvm::Value* Generator::makeOptional(llvm::Value* present, llvm::Value* value, const Type* type)
{
    type = sema::canonical(type);
    if (sema::isWordOptional(type)) {
        return builder_.CreateSelect(present, value, llvm::ConstantPointerNull::get(builder_.getPtrTy()));
    }
    // An absent optional always holds the zero value (so releasing it is harmless).
    llvm::Value* payload = builder_.CreateSelect(present, value, llvm::Constant::getNullValue(value->getType()));
    llvm::Value* result = llvm::UndefValue::get(llvmType(type));
    result = builder_.CreateInsertValue(result, present, {0});
    return builder_.CreateInsertValue(result, payload, {1});
}

llvm::Value* Generator::emitOptionalCompare(const BinarySend* send, const sema::SendInfo& info)
{
    bool leftNil = model_.typeOf(send->receiver)->kind == TypeKind::nilType;
    const Node* operand = leftNil ? send->argument : send->receiver;
    llvm::Value* value = emitAs(operand, model_.typeOf(operand));
    llvm::Value* present = optionalPresent(value, info.operandType);
    return info.op == "=" ? builder_.CreateNot(present) : present;
}

llvm::Value* Generator::emitInlinedIfNil(const KeywordSend* send, const sema::SendInfo& info)
{
    const Type* optional = sema::canonical(info.operandType);
    llvm::Value* value = emitAs(send->receiver, optional);
    llvm::Value* present = optionalPresent(value, optional);
    llvm::BasicBlock* nilBlock = llvm::BasicBlock::Create(context_, "ifnil", function_);
    llvm::BasicBlock* valueBlock = llvm::BasicBlock::Create(context_, "ifnotnil", function_);
    llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "nilend", function_);
    builder_.CreateCondBr(present, valueBlock, nilBlock);

    const Type* resultType = info.resultType;
    bool wantsValue = resultType->kind != TypeKind::voidType;
    std::vector<std::string> parts;
    for (size_t start = 0; start < send->selector.size();) {
        size_t colon = send->selector.find(':', start);
        parts.push_back(send->selector.substr(start, colon - start + 1));
        start = colon + 1;
    }
    std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> incoming;
    auto branch = [&](llvm::BasicBlock* start, bool forNil) {
        builder_.SetInsertPoint(start);
        llvm::Value* result = nullptr;
        for (size_t i = 0; i < parts.size(); ++i) {
            if ((parts[i] == "ifNil:") != forNil) {
                continue;
            }
            auto literal = static_cast<const BlockLiteral*>(send->arguments[i]);
            if (!forNil) {
                const sema::LocalInfo* bound = model_.blockOf(literal)->params[0];
                llvm::Value* inner = optionalValue(value, optional);
                if (!isStackOnly(bound)) {
                    retainValue(inner, bound->type);
                }
                storeLocal(bound, inner);
            }
            size_t mark = temporaries_.size();
            result = emitInlinedBlock(literal, wantsValue ? resultType : nullptr);
            flushTemporaries(mark);
        }
        if (!blockTerminated()) {
            if (wantsValue) {
                incoming.push_back({result, builder_.GetInsertBlock()});
            }
            builder_.CreateBr(merge);
        }
    };
    branch(nilBlock, true);
    branch(valueBlock, false);
    builder_.SetInsertPoint(merge);
    if (!wantsValue) {
        return nullptr;
    }
    if (incoming.empty()) {
        return llvm::UndefValue::get(llvmType(resultType));
    }
    llvm::PHINode* phi = builder_.CreatePHI(llvmType(resultType), static_cast<unsigned>(incoming.size()));
    for (const auto& [v, from] : incoming) {
        phi->addIncoming(v, from);
    }
    return phi;
}

// `x ifNil: d`: owned, like any send's result; `d` is evaluated only when `x` is nil.
llvm::Value* Generator::emitOptionalOr(const KeywordSend* send, const sema::SendInfo& info)
{
    const Type* optional = sema::canonical(info.operandType);
    const Type* resultType = info.resultType;
    llvm::Value* value = emitAs(send->receiver, optional);
    llvm::Value* present = optionalPresent(value, optional);
    llvm::BasicBlock* valueBlock = llvm::BasicBlock::Create(context_, "or.value", function_);
    llvm::BasicBlock* fallbackBlock = llvm::BasicBlock::Create(context_, "or.default", function_);
    llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "or.end", function_);
    builder_.CreateCondBr(present, valueBlock, fallbackBlock);

    builder_.SetInsertPoint(valueBlock);
    bool keepsOptional = sema::isOptional(resultType);
    llvm::Value* kept = keepsOptional ? value : optionalValue(value, optional);
    retainValue(kept, keepsOptional ? optional : optional->inner);
    kept = keepsOptional ? coerce(kept, optional, resultType) : coerce(kept, optional->inner, resultType);
    llvm::BasicBlock* valueEnd = builder_.GetInsertBlock();
    builder_.CreateBr(merge);

    builder_.SetInsertPoint(fallbackBlock);
    size_t mark = temporaries_.size();
    llvm::Value* fallback = emitOwnedAs(send->arguments[0], resultType);
    flushTemporaries(mark);
    llvm::BasicBlock* fallbackEnd = builder_.GetInsertBlock();
    builder_.CreateBr(merge);

    builder_.SetInsertPoint(merge);
    llvm::PHINode* phi = builder_.CreatePHI(llvmType(resultType), 2, "or");
    phi->addIncoming(kept, valueEnd);
    phi->addIncoming(fallback, fallbackEnd);
    return phi;
}

// ---------------------------------------------------------------------------
// conversions

llvm::Value* Generator::coerce(llvm::Value* value, const Type* from, const Type* to)
{
    from = sema::canonical(from);
    to = sema::canonical(to);
    if (from == to || to == nullptr || from == nullptr) {
        return value;
    }
    if (sema::isOptional(to)) {
        if (from->kind == TypeKind::nilType) {
            return defaultValue(to);
        }
        if (sema::isOptional(from) || sema::isWordOptional(to)) {
            return value;
        }
        llvm::Value* inner = widen(value, from, to->inner);
        return makeOptional(builder_.getTrue(), inner, to);
    }
    if (sema::isSubrange(to)) {
        // Checked conversion into a subrange: trap when out of range.
        if (sema::isEnum(to->inner)) {
            llvm::Value* ordinal = enumOrdinal(value, to->enumInfo);
            llvm::Value* inRange = builder_.CreateAnd(builder_.CreateICmpSGE(ordinal, builder_.getInt32(static_cast<uint32_t>(to->low))),
                                                      builder_.CreateICmpSLE(ordinal, builder_.getInt32(static_cast<uint32_t>(to->high))));
            trapIf(builder_.CreateNot(inRange), abi::TrapReason::valueOutOfRange);
            return value;
        }
        return narrowToSubrange(value, from, to, true);
    }
    if (sema::isSubrange(from)) {
        return widen(value, from->inner, to);
    }
    return value;
}

// An integer into an integer subrange, through 128 bits so every source fits; `checked`
// is false only where sema/ranges.h proves the value is in range.
llvm::Value* Generator::narrowToSubrange(llvm::Value* value, const Type* from, const Type* to, bool checked)
{
    const Type* source = sema::decay(from);
    llvm::Type* wide = builder_.getIntNTy(128);
    llvm::Value* extended = source->isSigned ? builder_.CreateSExt(value, wide) : builder_.CreateZExt(value, wide);
    if (checked) {
        llvm::Value* inRange = builder_.CreateAnd(
            builder_.CreateICmpSGE(extended, llvm::ConstantInt::get(wide, static_cast<uint64_t>(to->low), true)),
            builder_.CreateICmpSLE(extended, llvm::ConstantInt::get(wide, static_cast<uint64_t>(to->high), true)));
        trapIf(builder_.CreateNot(inRange), abi::TrapReason::valueOutOfRange);
    }
    return builder_.CreateTrunc(extended, llvmType(to));
}

// ---------------------------------------------------------------------------
// enums

// The next member, or the one before; traps past the ends.
llvm::Value* Generator::neighbour(llvm::Value* value, const Type* type, const sema::EnumInfo* info, bool next)
{
    llvm::Value* ordinal = enumOrdinal(value, info);
    int64_t low = sema::isSubrange(type) ? type->low : 0;
    int64_t high = sema::isSubrange(type) ? type->high : static_cast<int64_t>(info->members.size()) - 1;
    trapIf(builder_.CreateICmpEQ(ordinal, builder_.getInt32(static_cast<uint32_t>(next ? high : low))), abi::TrapReason::ordinalOutOfRange);
    return enumMember(builder_.CreateAdd(ordinal, builder_.getInt32(next ? 1 : static_cast<uint32_t>(-1))), info);
}

llvm::Value* Generator::emitStep(const Node* node, const sema::SendInfo& send)
{
    const Node* receiver = sema::sendReceiver(node);
    auto keyword = nodeCast<KeywordSend>(node);
    const Type* type = sema::canonical(send.operandType);
    ChangedPlace place = openPlace(receiver);
    if (send.enumInfo != nullptr) {
        beginChange(place);
        llvm::Value* value = builder_.CreateLoad(llvmType(type), place.address);
        builder_.CreateStore(neighbour(value, type, send.enumInfo, send.op == "+"), place.address);
        endChange(place, receiver);
        return nullptr;
    }
    const Type* base = sema::isSubrange(type) ? sema::canonical(type->inner) : type;
    llvm::Value* amount = keyword != nullptr         ? emitAs(keyword->arguments[0], base)
                          : sema::isFloating(base) ? llvm::ConstantFP::get(llvmType(base), 1.0)
                                                   : llvm::ConstantInt::get(llvmType(base), 1);
    beginChange(place);
    llvm::Value* value = coerce(builder_.CreateLoad(llvmType(type), place.address), type, base);
    OverflowMode mode = sema::cannotOverflow(node, model_) ? OverflowMode::wrap : send.overflow;
    value = arithmetic(send.op[0], value, amount, base, mode);
    if (base != type) {
        value = narrowToSubrange(value, base, type, true);
    }
    builder_.CreateStore(value, place.address);
    endChange(place, receiver);
    return nullptr;
}

llvm::GlobalVariable* Generator::enumValues(const sema::EnumInfo* info)
{
    auto it = enumValueTables_.find(info);
    if (it != enumValueTables_.end()) {
        return it->second;
    }
    llvm::Type* storage = llvmType(info->storage);
    std::vector<llvm::Constant*> values;
    for (const sema::EnumMemberInfo& member : info->members) {
        values.push_back(llvm::ConstantInt::get(storage, member.value));
    }
    llvm::ArrayType* type = llvm::ArrayType::get(storage, values.size());
    auto global = new llvm::GlobalVariable(*module_, type, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(type, values),
                                           "bob." + info->name + ".values");
    enumValueTables_[info] = global;
    return global;
}

// `i32 find(storage value)`: the member's ordinal, or -1.
llvm::Function* Generator::enumFindFunction(const sema::EnumInfo* info)
{
    auto it = enumFinders_.find(info);
    if (it != enumFinders_.end()) {
        return it->second;
    }
    llvm::Type* storage = llvmType(info->storage);
    auto* function = llvm::Function::Create(llvm::FunctionType::get(builder_.getInt32Ty(), {storage}, false), llvm::GlobalValue::InternalLinkage,
                                            "bob." + info->name + ".find", module_.get());
    enumFinders_[info] = function;
    llvm::IRBuilder<> b(llvm::BasicBlock::Create(context_, "entry", function));
    llvm::BasicBlock* missing = llvm::BasicBlock::Create(context_, "missing", function);
    llvm::SwitchInst* dispatch = b.CreateSwitch(function->getArg(0), missing, static_cast<unsigned>(info->members.size()));
    for (const sema::EnumMemberInfo& member : info->members) {
        llvm::BasicBlock* found = llvm::BasicBlock::Create(context_, "found", function);
        dispatch->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(storage, member.value)), found);
        llvm::IRBuilder<>(found).CreateRet(b.getInt32(member.ordinal));
    }
    llvm::IRBuilder<>(missing).CreateRet(b.getInt32(static_cast<uint32_t>(-1)));
    return function;
}

llvm::Value* Generator::enumOrdinal(llvm::Value* value, const sema::EnumInfo* info)
{
    if (info->dense) {
        return builder_.CreateZExtOrTrunc(value, builder_.getInt32Ty());
    }
    return builder_.CreateCall(enumFindFunction(info), {value});
}

llvm::Value* Generator::enumMember(llvm::Value* ordinal, const sema::EnumInfo* info)
{
    llvm::Type* storage = llvmType(info->storage);
    if (info->dense) {
        return builder_.CreateZExtOrTrunc(ordinal, storage);
    }
    llvm::GlobalVariable* table = enumValues(info);
    llvm::Value* at = builder_.CreateGEP(table->getValueType(), table, {builder_.getInt32(0), ordinal});
    return builder_.CreateLoad(storage, at);
}

void Generator::emitOrdinalLoop(const sema::LocalInfo* local, const Type* elementType, llvm::Value* low, llvm::Value* high,
                                const std::vector<Node*>& body, llvm::Value* setMask)
{
    elementType = sema::canonical(elementType);
    llvm::Type* i64 = builder_.getInt64Ty();
    low = builder_.CreateSExtOrTrunc(low, i64);
    high = builder_.CreateSExtOrTrunc(high, i64);
    llvm::AllocaInst* counter = entryAlloca(i64, "ordinal");
    builder_.CreateStore(low, counter);

    llvm::BasicBlock* bodyBlock = llvm::BasicBlock::Create(context_, "each.body", function_);
    llvm::BasicBlock* run = llvm::BasicBlock::Create(context_, "each.run", function_);
    llvm::BasicBlock* step = llvm::BasicBlock::Create(context_, "each.step", function_);
    llvm::BasicBlock* increment = llvm::BasicBlock::Create(context_, "each.inc", function_);
    llvm::BasicBlock* exit = llvm::BasicBlock::Create(context_, "each.end", function_);
    builder_.CreateCondBr(builder_.CreateICmpSLE(low, high), bodyBlock, exit);
    placeHere({step, increment});

    builder_.SetInsertPoint(bodyBlock);
    llvm::Value* position = builder_.CreateLoad(i64, counter);
    llvm::Value* element = nullptr;
    if (sema::isOrdinal(elementType)) {
        element = enumMember(builder_.CreateTrunc(position, builder_.getInt32Ty()), elementType->enumInfo);
    }
    else {
        element = builder_.CreateTrunc(position, llvmType(elementType));
    }
    if (setMask != nullptr) {
        llvm::Value* bit = builder_.CreateShl(llvm::ConstantInt::get(setMask->getType(), 1), builder_.CreateZExtOrTrunc(element, setMask->getType()));
        builder_.CreateCondBr(builder_.CreateICmpNE(builder_.CreateAnd(setMask, bit), llvm::ConstantInt::get(setMask->getType(), 0)), run, step);
    }
    else {
        builder_.CreateBr(run);
    }
    builder_.SetInsertPoint(run);
    store(local, widen(element, elementType, local->type));
    pushLoop(exit, step);
    emitLoopBody(body);
    loops_.pop_back();
    leaveBody(step, body);

    builder_.SetInsertPoint(step);
    llvm::Value* current = builder_.CreateLoad(i64, counter);
    builder_.CreateCondBr(builder_.CreateICmpEQ(current, high), exit, increment);
    builder_.SetInsertPoint(increment);
    builder_.CreateStore(builder_.CreateAdd(current, llvm::ConstantInt::get(i64, 1)), counter);
    builder_.CreateBr(bodyBlock);
    builder_.SetInsertPoint(exit);
}

llvm::Value* Generator::emitEnumSend(const Node* node, const sema::SendInfo& send)
{
    auto unary = nodeCast<UnarySend>(node);
    auto keyword = nodeCast<KeywordSend>(node);
    const Type* type = sema::canonical(send.operandType);
    switch (send.kind) {
    case SendKind::constant:
        return llvm::ConstantInt::get(llvmType(send.resultType), send.constant);
    case SendKind::enumValue:
    case SendKind::distinctValue:
        return emitAs(unary->receiver, type);
    case SendKind::enumOrdinal:
        return enumOrdinal(emitAs(unary->receiver, type), send.enumInfo);
    case SendKind::enumIs: {
        llvm::Value* tag = builder_.CreateExtractValue(emitAs(keyword->receiver, type), {0});
        return builder_.CreateICmpEQ(tag, llvm::ConstantInt::get(tag->getType(), send.constant));
    }
    case SendKind::enumQuery: {
        // The payload is read only under the tag test: another member's bytes needn't be a valid value of this type.
        llvm::Value* slot = spill(emitAs(unary->receiver, type), "query");
        auto layout = llvm::cast<llvm::StructType>(llvmType(type));
        llvm::Value* tag = builder_.CreateLoad(layout->getElementType(0), builder_.CreateStructGEP(layout, slot, 0));
        llvm::Value* present = builder_.CreateICmpEQ(tag, llvm::ConstantInt::get(tag->getType(), send.constant));
        const Type* payload = send.enumInfo->members[static_cast<size_t>(send.constant)].payload;
        llvm::Type* payloadType = llvmType(payload);
        llvm::BasicBlock* start = builder_.GetInsertBlock();
        llvm::BasicBlock* read = llvm::BasicBlock::Create(context_, "query.read", function_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "query.end", function_);
        builder_.CreateCondBr(present, read, done);
        builder_.SetInsertPoint(read);
        llvm::Value* loaded = builder_.CreateLoad(payloadType, builder_.CreateStructGEP(layout, slot, 1));
        retainValue(loaded, payload);
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
        llvm::PHINode* value = builder_.CreatePHI(payloadType, 2);
        value->addIncoming(loaded, read);
        value->addIncoming(llvm::Constant::getNullValue(payloadType), start);
        return makeOptional(present, value, send.resultType);
    }
    case SendKind::enumSucc:
    case SendKind::enumPred: {
        return neighbour(emitAs(unary->receiver, type), type, send.enumInfo, send.kind == SendKind::enumSucc);
    }
    case SendKind::enumFromValue: {
        llvm::Value* value = emitAs(keyword->arguments[0], send.enumInfo->storage);
        llvm::Value* ordinal = builder_.CreateCall(enumFindFunction(send.enumInfo), {value});
        int64_t low = sema::isSubrange(type) ? type->low : 0;
        int64_t high = sema::isSubrange(type) ? type->high : static_cast<int64_t>(send.enumInfo->members.size()) - 1;
        llvm::Value* ok = builder_.CreateAnd(builder_.CreateICmpSGE(ordinal, builder_.getInt32(static_cast<uint32_t>(low))),
                                             builder_.CreateICmpSLE(ordinal, builder_.getInt32(static_cast<uint32_t>(high))));
        return makeOptional(ok, value, send.resultType);
    }
    case SendKind::enumName: {
        const sema::EnumInfo* info = send.enumInfo;
        llvm::GlobalVariable* table = enumNameTable(info);
        llvm::Value* ordinal = sema::isPayloadEnum(type) ? builder_.CreateZExt(payloadEnumTag(emitAs(unary->receiver, type)), builder_.getInt32Ty())
                                                         : enumOrdinal(emitAs(unary->receiver, type), info);
        // Names are inline or immortal literals: the result needs no release, but follows the owned convention.
        return builder_.CreateLoad(stringType(), builder_.CreateGEP(table->getValueType(), table, {builder_.getInt32(0), ordinal}));
    }
    case SendKind::distinctFromValue:
        return emitAs(keyword->arguments[0], type);
    case SendKind::opaqueValue:
        return builder_.CreatePtrToInt(emitAs(unary->receiver, type), builder_.getInt64Ty());
    case SendKind::opaqueFromValue:
        return builder_.CreateIntToPtr(emitAs(keyword->arguments[0], type), builder_.getPtrTy());
    case SendKind::subrangeFromValue: {
        const Type* target = sema::canonical(send.resultType)->inner;
        llvm::Value* value = emitAs(keyword->arguments[0], type);
        llvm::Type* wide = builder_.getIntNTy(128);
        llvm::Value* extended = type->isSigned ? builder_.CreateSExt(value, wide) : builder_.CreateZExt(value, wide);
        llvm::Value* ok = builder_.CreateAnd(builder_.CreateICmpSGE(extended, llvm::ConstantInt::get(wide, static_cast<uint64_t>(target->low), true)),
                                             builder_.CreateICmpSLE(extended, llvm::ConstantInt::get(wide, static_cast<uint64_t>(target->high), true)));
        return makeOptional(ok, builder_.CreateTrunc(extended, llvmType(target)), send.resultType);
    }
    case SendKind::inlineEnumDo: {
        auto literal = static_cast<const BlockLiteral*>(keyword->arguments[0]);
        bool whole = sema::isEnum(type);
        int64_t low = whole ? 0 : type->low;
        int64_t high = whole ? static_cast<int64_t>(type->enumInfo->members.size()) - 1 : type->high;
        inlinedLoopBodies_.insert(&literal->statements);
        emitOrdinalLoop(model_.blockOf(literal)->params[0], type, builder_.getInt64(static_cast<uint64_t>(low)),
                        builder_.getInt64(static_cast<uint64_t>(high)), literal->statements, nullptr);
        locateEnd(literal);
        return nullptr;
    }
    default:
        return nullptr;
    }
}

// ---------------------------------------------------------------------------
// enum sets: bit n is the member whose value is n

llvm::Value* Generator::bitOf(llvm::Value* member, const Type* setType)
{
    llvm::Type* mask = llvmType(setType);
    return builder_.CreateShl(llvm::ConstantInt::get(mask, 1), builder_.CreateZExtOrTrunc(member, mask));
}

llvm::Value* Generator::emitBitSetSend(const Node* node, const sema::SendInfo& send)
{
    const Type* type = sema::canonical(send.operandType);
    llvm::Type* mask = type != nullptr && sema::isBitSet(type) ? llvmType(type) : nullptr;
    switch (send.kind) {
    case SendKind::bitSetLiteral: {
        llvm::Value* result = llvm::ConstantInt::get(mask, 0);
        for (const Node* element : static_cast<const ArrayLiteral*>(node)->elements) {
            result = builder_.CreateOr(result, bitOf(emitAs(element, type->inner), type));
        }
        return result;
    }
    case SendKind::bitSetOp: {
        auto binary = static_cast<const BinarySend*>(node);
        llvm::Value* a = emitAs(binary->receiver, type);
        llvm::Value* b = emitAs(binary->argument, type);
        if (send.op == "+") {
            return builder_.CreateOr(a, b);
        }
        if (send.op == "-") {
            return builder_.CreateAnd(a, builder_.CreateNot(b));
        }
        return builder_.CreateAnd(a, b);
    }
    case SendKind::bitSetIncludes: {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* set = emitAs(keyword->receiver, type);
        llvm::Value* bit = bitOf(emitAs(keyword->arguments[0], type->inner), type);
        return builder_.CreateICmpNE(builder_.CreateAnd(set, bit), llvm::ConstantInt::get(mask, 0));
    }
    case SendKind::bitSetCount: {
        llvm::Value* set = emitAs(static_cast<const UnarySend*>(node)->receiver, type);
        return builder_.CreateZExtOrTrunc(builder_.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, set), llvmType(send.resultType));
    }
    case SendKind::bitSetValue:
        return emitAs(static_cast<const UnarySend*>(node)->receiver, type);
    case SendKind::bitSetIsEmpty:
        return builder_.CreateICmpEQ(emitAs(static_cast<const UnarySend*>(node)->receiver, type), llvm::ConstantInt::get(mask, 0));
    case SendKind::bitSetFromValue: {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* value = emitAs(keyword->arguments[0], model_.typeOf(keyword->arguments[0]));
        value = builder_.CreateZExtOrTrunc(value, mask);
        uint64_t valid = 0;
        for (const sema::EnumMemberInfo& member : type->inner->enumInfo->members) {
            valid |= uint64_t(1) << member.value;
        }
        llvm::Value* ok = builder_.CreateICmpEQ(builder_.CreateAnd(value, llvm::ConstantInt::get(mask, ~valid, false, true)), llvm::ConstantInt::get(mask, 0));
        return makeOptional(ok, value, send.resultType);
    }
    case SendKind::bitSetMutate: {
        auto keyword = static_cast<const KeywordSend*>(node);
        ChangedPlace place = openContainer(keyword->receiver);
        llvm::Value* bit = bitOf(emitAs(keyword->arguments[0], type->inner), type);
        beginChange(place);
        llvm::Value* set = builder_.CreateLoad(mask, place.address);
        builder_.CreateStore(send.op == "add:" ? builder_.CreateOr(set, bit) : builder_.CreateAnd(set, builder_.CreateNot(bit)), place.address);
        endChange(place, keyword->receiver);
        return nullptr;
    }
    default:
        return nullptr;
    }
}

}
