// Pointers and slices (design §6.5). A pointer is a plain `ptr`; a slice is
// { ptr, i64 count }. Every access through a volatilePointer is one volatile
// load or store of exactly the accessed type.

#include "codegenInternal.h"
#include "layout.h"

namespace bob::codegen::detail {

namespace {

const Type* pointerOf(const Type* type)
{
    type = sema::canonical(type);
    return sema::isOptional(type) ? sema::canonical(type->inner) : type;
}

}

bool Generator::placeAccess(const Node* place, llvm::Align& align) const
{
    bool isVolatile = false;
    bool packed = false;
    const Node* root = place;
    for (;;) {
        // An element of a fixed array is part of what holds the array.
        if (auto element = nodeCast<KeywordSend>(root); element != nullptr && element->selector == "at:" &&
                                                        sema::canonical(model_.typeOf(element->receiver))->kind == TypeKind::fixedArray) {
            root = element->receiver;
            continue;
        }
        auto access = nodeCast<FieldAccess>(root);
        if (access == nullptr || model_.selfFieldRefs.count(root->id) != 0) {
            break;
        }
        root = access->receiver;
        const Type* base = sema::canonical(model_.typeOf(access->receiver));
        if (sema::isPointer(base)) {
            isVolatile = isVolatile || base->isVolatile;
            base = base->inner;
        }
        packed = packed || (base->kind == TypeKind::record && base->record->packed);
    }
    if (auto self = model_.selfFieldRefs.find(root->id); self != model_.selfFieldRefs.end() && self->second->owner == nullptr) {
        packed = packed || sema::canonical(message_->self->type)->record->packed;
    }
    align = llvm::Align(packed ? 1 : sema::alignmentOf(model_.typeOf(place)));
    return isVolatile;
}

bool Generator::throughPointer(const Node* place) const
{
    auto access = nodeCast<FieldAccess>(place);
    return access != nullptr && (sema::isPointer(model_.typeOf(access->receiver)) || throughPointer(access->receiver));
}

Generator::ChangedPlace Generator::openContainer(const Node* receiver)
{
    while (auto attributed = nodeCast<AttributedExpr>(receiver)) {
        receiver = attributed->expression;
    }
    if (model_.writeBacks.count(receiver->id) != 0) {
        return openPlace(receiver);
    }
    ChangedPlace place;
    place.address = emitAddress(receiver);
    return place;
}

Generator::ChangedPlace Generator::openPlace(const Node* receiver)
{
    while (auto attributed = nodeCast<AttributedExpr>(receiver)) {
        receiver = attributed->expression;
    }
    ChangedPlace place;
    // Already open: the setter of a value is sent to the place its getter was.
    if (auto held = heldReceivers_.find(receiver); held != heldReceivers_.end() && held->second.address != nullptr) {
        place.address = held->second.address;
        return place;
    }
    if (model_.writeBacks.count(receiver->id) != 0) {
        place.accessor = static_cast<const UnarySend*>(receiver);
        const Node* object = place.accessor->receiver;
        const Type* type = model_.typeOf(object);
        if (!sema::isClass(type)) {
            place.holder = std::make_shared<ChangedPlace>(openPlace(object));
        }
        else if (object->kind != NodeKind::superExpr) {
            HeldReceiver held;
            held.value = emitAs(object, nullptr);
            held.type = type;
            heldReceivers_[object] = held;
        }
        return place;
    }
    place.node = receiver;
    place.address = emitAddress(receiver);
    const sema::FieldInfo* field = assignedField(receiver);
    llvm::Align align;
    bool isVolatile = placeAccess(receiver, align);
    if ((field != nullptr && field->bitWidth != 0) || isVolatile || align.value() < sema::alignmentOf(model_.typeOf(receiver))) {
        place.home = place.address;
    }
    return place;
}

void Generator::beginChange(ChangedPlace& place)
{
    if (place.accessor != nullptr) {
        const Node* object = place.accessor->receiver;
        const Type* type = model_.typeOf(place.accessor);
        if (place.holder != nullptr) {
            beginChange(*place.holder);
            HeldReceiver held;
            held.address = place.holder->address;
            held.type = model_.typeOf(object);
            heldReceivers_[object] = held;
        }
        if (model_.writeBackOf(place.accessor) == nullptr) {
            place.address = fieldAddress(emitAs(object, nullptr), model_.sendOf(place.accessor)->field);
            return;
        }
        llvm::Value* value = emit(place.accessor);
        place.address = entryAlloca(llvmType(type), "changed");
        builder_.CreateStore(value, place.address);
        return;
    }
    if (place.home == nullptr) {
        return;
    }
    const Type* type = model_.typeOf(place.node);
    const sema::FieldInfo* field = assignedField(place.node);
    llvm::Align align;
    bool isVolatile = placeAccess(place.node, align);
    llvm::Value* value = builder_.CreateAlignedLoad(llvmType(type), place.home, align, isVolatile);
    place.address = entryAlloca(llvmType(type), "changed");
    builder_.CreateStore(field != nullptr && field->bitWidth != 0 ? extractBits(value, field) : value, place.address);
}

void Generator::endChange(ChangedPlace& place, const Node* receiver)
{
    if (place.accessor != nullptr) {
        const Node* object = place.accessor->receiver;
        if (const KeywordSend* setter = model_.writeBackOf(place.accessor)) {
            const Type* type = model_.typeOf(place.accessor);
            HeldReceiver changed;
            changed.address = place.address;
            changed.type = type;
            heldReceivers_[setter->arguments[0]] = changed;
            emitSend(setter, *model_.sendOf(setter));
            heldReceivers_.erase(setter->arguments[0]);
            if (sema::needsCleanup(type)) {
                addTemporary(builder_.CreateLoad(llvmType(type), place.address), type);
            }
        }
        if (place.holder != nullptr) {
            endChange(*place.holder, object);
        }
        heldReceivers_.erase(object);
    }
    else if (place.home != nullptr) {
        llvm::Type* type = llvmType(model_.typeOf(place.node));
        const sema::FieldInfo* field = assignedField(place.node);
        llvm::Align align;
        bool isVolatile = placeAccess(place.node, align);
        llvm::Value* value = builder_.CreateLoad(type, place.address);
        if (field != nullptr && field->bitWidth != 0) {
            value = insertBits(builder_.CreateAlignedLoad(type, place.home, align, isVolatile), field, value);
        }
        builder_.CreateAlignedStore(value, place.home, align, isVolatile);
    }
    // A send that answers its receiver answers the changed value.
    if (auto held = heldReceivers_.find(receiver); held != heldReceivers_.end()) {
        held->second.address = place.address;
    }
}

llvm::Value* Generator::emitPointerSend(const Node* node, const sema::SendInfo& send)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    const Node* receiver = nullptr;
    std::vector<const Node*> arguments;
    if (auto unary = nodeCast<UnarySend>(node)) {
        receiver = unary->receiver;
    }
    else if (auto keyword = nodeCast<KeywordSend>(node)) {
        receiver = keyword->receiver;
        arguments.assign(keyword->arguments.begin(), keyword->arguments.end());
    }
    const Type* type = sema::canonical(send.operandType);
    auto pointeeAlign = [&](const Type* pointer) { return llvm::Align(sema::alignmentOf(pointerOf(pointer)->inner)); };
    switch (send.kind) {
    case SendKind::pointerAddress: {
        const Node* place = receiver;
        while (auto attributed = nodeCast<AttributedExpr>(place)) {
            place = attributed->expression;
        }
        return emitAddress(place);
    }
    case SendKind::pointerLoad:
        return builder_.CreateAlignedLoad(llvmType(type->inner), emitAs(receiver, nullptr), pointeeAlign(type), type->isVolatile, "contents");
    case SendKind::pointerStore: {
        llvm::Value* pointer = emitAs(receiver, nullptr);
        builder_.CreateAlignedStore(emitAs(arguments[0], type->inner), pointer, pointeeAlign(type), type->isVolatile);
        return nullptr;
    }
    case SendKind::pointerAdvance:
        return builder_.CreateGEP(llvmType(type->inner), emitAs(receiver, nullptr), {emitAs(arguments[0], model_.types.int64())}, "advanced");
    case SendKind::pointerFromInteger: {
        // Checked: 0 only into an optional pointer, and aligned for what it points at.
        llvm::Value* address = emitAs(receiver, type);
        uint64_t align = sema::alignmentOf(pointerOf(send.resultType)->inner);
        if (align > 1) {
            trapIf(builder_.CreateICmpNE(builder_.CreateAnd(address, builder_.getInt64(align - 1)), builder_.getInt64(0)), abi::TrapReason::invalidPointer);
        }
        if (sema::isPointer(send.resultType)) {
            trapIf(builder_.CreateICmpEQ(address, builder_.getInt64(0)), abi::TrapReason::invalidPointer);
        }
        return builder_.CreateIntToPtr(address, ptr, "pointer");
    }
    case SendKind::pointerCast: {
        llvm::Value* pointer = emitAs(receiver, nullptr);
        uint64_t from = sema::alignmentOf(type->inner);
        uint64_t to = sema::alignmentOf(pointerOf(send.resultType)->inner);
        if (to > from) {
            llvm::Value* address = builder_.CreatePtrToInt(pointer, i64);
            trapIf(builder_.CreateICmpNE(builder_.CreateAnd(address, builder_.getInt64(to - 1)), builder_.getInt64(0)), abi::TrapReason::invalidPointer);
        }
        return pointer;
    }
    case SendKind::pointerToInteger:
        return builder_.CreatePtrToInt(emitAs(receiver, nullptr), i64, "address");
    case SendKind::pointerSlice: {
        llvm::Value* pointer = emitAs(receiver, nullptr);
        llvm::Value* count = emitAs(arguments[0], model_.types.int64());
        trapIf(builder_.CreateICmpSLT(count, builder_.getInt64(0)), abi::TrapReason::valueOutOfRange);
        llvm::Value* slice = llvm::UndefValue::get(llvmType(send.resultType));
        slice = builder_.CreateInsertValue(slice, pointer, {0});
        return builder_.CreateInsertValue(slice, count, {1});
    }
    case SendKind::sliceCount:
    case SendKind::sliceIsEmpty: {
        llvm::Value* count = builder_.CreateExtractValue(emitAs(receiver, nullptr), {1}, "count");
        return send.kind == SendKind::sliceCount ? count : builder_.CreateICmpEQ(count, builder_.getInt64(0));
    }
    case SendKind::sliceAt:
    case SendKind::sliceAtPut: {
        llvm::Value* slice = emitAs(receiver, nullptr);
        llvm::Value* index = emitAs(arguments[0], model_.types.int64());
        trapIf(builder_.CreateICmpUGE(index, builder_.CreateExtractValue(slice, {1})), abi::TrapReason::indexOutOfRange);
        llvm::Value* address = builder_.CreateInBoundsGEP(llvmType(type->inner), builder_.CreateExtractValue(slice, {0}), {index});
        if (send.kind == SendKind::sliceAt) {
            llvm::Value* element = builder_.CreateLoad(llvmType(type->inner), address, "element");
            if (borrowedReads_.count(node) == 0) {
                retainValue(element, type->inner);   // only the core's slices hold references
            }
            return element;
        }
        storeReference(address, emitOwnedAs(arguments[1], type->inner), type->inner);
        return nullptr;
    }
    default:
        return nullptr;
    }
}

}
