// Tuples (design §3.6, decision D1): a tuple is an anonymous record laid out as an LLVM
// literal struct, so a named tuple and the unnamed one with the same elements share it.

#include "codegenInternal.h"

namespace bob::codegen::detail {

llvm::Value* Generator::emitTupleLiteral(const Node* node, const sema::SendInfo& send)
{
    const Type* type = sema::canonical(send.resultType);
    const std::vector<Node*>& elements = node->kind == NodeKind::tupleLiteral ? static_cast<const TupleLiteral*>(node)->elements
                                                                              : static_cast<const ArrayLiteral*>(node)->elements;
    llvm::Value* value = llvm::UndefValue::get(llvmType(type));
    for (const sema::FieldInfo& field : type->record->fields) {
        value = builder_.CreateInsertValue(value, emitOwnedAs(elements[field.index], field.type), {recordSlot(type->record, field.index)});
    }
    return value;
}

void Generator::bindPattern(const std::vector<Node*>& pattern, llvm::Value* tuple, const Type* type, bool declares)
{
    type = sema::canonical(type);
    for (size_t i = 0; i < pattern.size(); ++i) {
        const sema::LocalInfo* local = model_.localOf(pattern[i]);
        if (local == nullptr) {
            continue;
        }
        const sema::FieldInfo& field = type->record->fields[i];
        llvm::Value* element = builder_.CreateExtractValue(tuple, {recordSlot(type->record, field.index)}, local->name);
        retainValue(element, field.type);
        if (declares && model_.implicitDeclarations.count(pattern[i]->id) != 0 && isBoxed(local) && !loops_.empty()) {
            allocateBox(local);
        }
        storeLocal(local, widen(element, field.type, local->type));
    }
}

void Generator::emitDestructuring(const Destructuring* statement)
{
    const Type* type = model_.typeOf(statement->value);
    bindPattern(statement->elements, emitAs(statement->value, type), type, true);
}

llvm::Function* Generator::tupleEquals(const Type* type)
{
    type = sema::canonical(type);
    llvm::Function*& function = equalsFunctions_[type];
    if (function != nullptr) {
        return function;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    function = llvm::Function::Create(llvm::FunctionType::get(builder_.getInt1Ty(), {ptr, ptr}, false), llvm::GlobalValue::InternalLinkage,
                                      "bob.equals." + std::to_string(equalsFunctions_.size()), module_.get());
    function->addRetAttr(llvm::Attribute::ZExt);
    llvm::Function* savedFunction = function_;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    function_ = function;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
    llvm::StructType* layout = structType(type->record);
    llvm::BasicBlock* differ = llvm::BasicBlock::Create(context_, "differ", function);
    for (const sema::FieldInfo& field : type->record->fields) {
        unsigned slot = recordSlot(type->record, field.index);
        llvm::Value* a = builder_.CreateLoad(llvmType(field.type), builder_.CreateStructGEP(layout, function->getArg(0), slot));
        llvm::Value* b = builder_.CreateLoad(llvmType(field.type), builder_.CreateStructGEP(layout, function->getArg(1), slot));
        llvm::BasicBlock* next = llvm::BasicBlock::Create(context_, "next", function);
        builder_.CreateCondBr(valuesEqual(a, b, field.type), next, differ);
        builder_.SetInsertPoint(next);
    }
    builder_.CreateRet(builder_.getTrue());
    builder_.SetInsertPoint(differ);
    builder_.CreateRet(builder_.getFalse());
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

llvm::Function* Generator::tupleHash(const Type* type)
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
    llvm::StructType* layout = structType(type->record);
    llvm::Value* hash = builder_.getInt64(0x84222325CBF29CE4ull);
    for (const sema::FieldInfo& field : type->record->fields) {
        llvm::Value* element = builder_.CreateLoad(llvmType(field.type),
                                                   builder_.CreateStructGEP(layout, function->getArg(0), recordSlot(type->record, field.index)));
        llvm::Value* mixed = builder_.CreateMul(builder_.CreateXor(hash, valueHash(element, field.type)), builder_.getInt64(0x9E3779B97F4A7C15ull));
        hash = builder_.CreateXor(mixed, builder_.CreateLShr(mixed, builder_.getInt64(29)));
    }
    builder_.CreateRet(hash);
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

// Source form: `[count: 3, name: "x"]`, `[3, 'c', Color red]`.
llvm::Function* Generator::tuplePrint(const Type* type)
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
    llvm::StructType* layout = structType(type->record);
    std::vector<llvm::Value*> parts;
    std::vector<llvm::Value*> printed;
    std::string text = "[";
    for (const sema::FieldInfo& field : type->record->fields) {
        text += field.index == 0 ? "" : ", ";
        if (type->record->labelled) {
            text += field.name + ": ";
        }
        const Type* element = sema::decay(sema::canonical(field.type));
        std::string suffix;
        if (sema::isString(element)) {
            text += "\"";
            suffix = "\"";
        }
        else if (element->kind == TypeKind::character) {
            text += "'";
            suffix = "'";
        }
        else if (sema::isEnum(element)) {
            text += element->enumInfo->name + " ";
        }
        parts.push_back(stringLiteral(text));
        llvm::Value* value = builder_.CreateLoad(llvmType(field.type),
                                                 builder_.CreateStructGEP(layout, function->getArg(0), recordSlot(type->record, field.index)));
        llvm::Value* string = printString(value, field.type);
        parts.push_back(string);
        printed.push_back(string);
        text = suffix;
    }
    parts.push_back(stringLiteral(text + "]"));
    auto* arrayType = llvm::ArrayType::get(stringType(), parts.size());
    llvm::AllocaInst* array = entryAlloca(arrayType, "parts");
    for (size_t i = 0; i < parts.size(); ++i) {
        builder_.CreateStore(parts[i], builder_.CreateConstInBoundsGEP2_32(arrayType, array, 0, static_cast<unsigned>(i)));
    }
    llvm::Value* result = callStringResult("bobStringConcatN", {builder_.getPtrTy(), builder_.getInt64Ty()}, {array, builder_.getInt64(parts.size())});
    for (llvm::Value* string : printed) {
        releaseValue(string, model_.types.string());
    }
    builder_.CreateRet(result);
    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
    return function;
}

}
