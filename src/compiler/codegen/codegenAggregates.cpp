// Large aggregates (fixed arrays, big records) are emitted as whole values, which
// LLVM's instruction selector can't handle past a few thousand elements (and which
// make SROA slow). Their stores become memory intrinsics instead, and functions take
// and answer them through pointers (docs/semantics.md, "Large values").

#include "codegenInternal.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>

namespace bob::codegen::detail {

namespace {

constexpr uint64_t largeAggregateBytes = 256;

bool isLarge(const llvm::DataLayout& layout, llvm::Type* type)
{
    return type->isAggregateType() && layout.getTypeAllocSize(type).getFixedValue() >= largeAggregateBytes;
}

bool needsLowering(const llvm::DataLayout& layout, llvm::FunctionType* type)
{
    if (isLarge(layout, type->getReturnType())) {
        return true;
    }
    for (llvm::Type* param : type->params()) {
        if (isLarge(layout, param)) {
            return true;
        }
    }
    return false;
}

// A large result travels through a pointer passed first; a large parameter as a pointer to a copy.
llvm::FunctionType* loweredType(const llvm::DataLayout& layout, llvm::FunctionType* type)
{
    llvm::Type* ptr = llvm::PointerType::get(type->getContext(), 0);
    std::vector<llvm::Type*> params;
    bool resultByPointer = isLarge(layout, type->getReturnType());
    if (resultByPointer) {
        params.push_back(ptr);
    }
    for (llvm::Type* param : type->params()) {
        params.push_back(isLarge(layout, param) ? ptr : param);
    }
    llvm::Type* result = resultByPointer ? llvm::Type::getVoidTy(type->getContext()) : type->getReturnType();
    return llvm::FunctionType::get(result, params, type->isVarArg());
}

llvm::AllocaInst* entryTemporary(llvm::Function* function, llvm::Type* type, const llvm::DataLayout& layout)
{
    llvm::BasicBlock& entry = function->getEntryBlock();
    llvm::IRBuilder<> builder(&entry, entry.getFirstInsertionPt());
    llvm::AllocaInst* slot = builder.CreateAlloca(type, nullptr, "aggregate.copy");
    slot->setAlignment(layout.getPrefTypeAlign(type));
    return slot;
}

// Every use of the whole value `value` of `type` reads it from `address` instead, which
// holds the same bytes and doesn't change while those uses run.
void readThrough(llvm::Value* value, llvm::Value* address, llvm::Type* type, const llvm::DataLayout& layout)
{
    uint64_t size = layout.getTypeAllocSize(type).getFixedValue();
    llvm::Align align = layout.getPrefTypeAlign(type);
    std::vector<llvm::Use*> uses;
    for (llvm::Use& use : value->uses()) {
        uses.push_back(&use);
    }
    for (llvm::Use* use : uses) {
        auto user = llvm::cast<llvm::Instruction>(use->getUser());
        if (auto store = llvm::dyn_cast<llvm::StoreInst>(user); store != nullptr && store->getValueOperand() == value) {
            llvm::IRBuilder<> builder(store);
            builder.CreateMemMove(store->getPointerOperand(), store->getAlign(), address, align, size);
            store->eraseFromParent();
            continue;
        }
        if (auto extract = llvm::dyn_cast<llvm::ExtractValueInst>(user)) {
            llvm::IRBuilder<> builder(extract);
            std::vector<llvm::Value*> path{builder.getInt32(0)};
            for (unsigned index : extract->indices()) {
                path.push_back(builder.getInt32(index));
            }
            llvm::Value* field = builder.CreateInBoundsGEP(type, address, path);
            llvm::Value* loaded = builder.CreateLoad(extract->getType(), field);
            extract->replaceAllUsesWith(loaded);
            extract->eraseFromParent();
            continue;
        }
        llvm::Instruction* before = user;
        if (auto phi = llvm::dyn_cast<llvm::PHINode>(user)) {
            before = phi->getIncomingBlock(*use)->getTerminator();
        }
        llvm::IRBuilder<> builder(before);
        use->set(builder.CreateAlignedLoad(type, address, align));
    }
}

// The call passes its large arguments as pointers to copies and takes a large result
// through a pointer to a temporary.
void lowerCall(llvm::CallInst* call, const llvm::DataLayout& layout)
{
    llvm::FunctionType* oldType = call->getFunctionType();
    llvm::Function* caller = call->getFunction();
    llvm::IRBuilder<> builder(call);
    std::vector<llvm::Value*> arguments;
    llvm::AllocaInst* resultSlot = nullptr;
    if (isLarge(layout, oldType->getReturnType())) {
        resultSlot = entryTemporary(caller, oldType->getReturnType(), layout);
        arguments.push_back(resultSlot);
    }
    std::vector<llvm::LoadInst*> spent;
    for (llvm::Value* argument : call->args()) {
        llvm::Type* type = argument->getType();
        if (!isLarge(layout, type)) {
            arguments.push_back(argument);
            continue;
        }
        llvm::AllocaInst* copy = entryTemporary(caller, type, layout);
        uint64_t size = layout.getTypeAllocSize(type).getFixedValue();
        auto load = llvm::dyn_cast<llvm::LoadInst>(argument);
        if (load != nullptr && !load->isVolatile() && load->hasOneUse()) {
            // Copy where the value was read, so later writes to the source don't show.
            llvm::IRBuilder<> at(load);
            at.CreateMemMove(copy, copy->getAlign(), load->getPointerOperand(), load->getAlign(), size);
            spent.push_back(load);
        }
        else {
            builder.CreateStore(argument, copy);
        }
        arguments.push_back(copy);
    }
    llvm::CallInst* lowered = builder.CreateCall(loweredType(layout, oldType), call->getCalledOperand(), arguments);
    lowered->setCallingConv(call->getCallingConv());
    lowered->setDebugLoc(call->getDebugLoc());
    llvm::AttributeList old = call->getAttributes();
    unsigned shift = resultSlot != nullptr ? 1 : 0;
    std::vector<llvm::AttributeSet> params(arguments.size());
    for (unsigned i = 0; i < oldType->getNumParams(); ++i) {
        if (!isLarge(layout, oldType->getParamType(i))) {
            params[i + shift] = old.getParamAttrs(i);
        }
    }
    lowered->setAttributes(llvm::AttributeList::get(call->getContext(), old.getFnAttrs(),
                                                    resultSlot != nullptr ? llvm::AttributeSet() : old.getRetAttrs(), params));
    if (resultSlot != nullptr) {
        readThrough(call, resultSlot, oldType->getReturnType(), layout);
    }
    else if (!call->use_empty()) {
        call->replaceAllUsesWith(lowered);
    }
    lowered->takeName(call);
    call->eraseFromParent();
    for (llvm::LoadInst* load : spent) {
        load->eraseFromParent();
    }
}

void lowerFunction(llvm::Function* function, const llvm::DataLayout& layout)
{
    llvm::FunctionType* oldType = function->getFunctionType();
    llvm::FunctionType* newType = loweredType(layout, oldType);
    llvm::Function* lowered = llvm::Function::Create(newType, function->getLinkage(), function->getAddressSpace(), "", function->getParent());
    lowered->copyAttributesFrom(function);
    bool resultByPointer = isLarge(layout, oldType->getReturnType());
    unsigned shift = resultByPointer ? 1 : 0;
    llvm::AttributeList old = function->getAttributes();
    std::vector<llvm::AttributeSet> params(newType->getNumParams());
    for (unsigned i = 0; i < oldType->getNumParams(); ++i) {
        if (!isLarge(layout, oldType->getParamType(i))) {
            params[i + shift] = old.getParamAttrs(i);
        }
    }
    lowered->setAttributes(llvm::AttributeList::get(function->getContext(), old.getFnAttrs(),
                                                    resultByPointer ? llvm::AttributeSet() : old.getRetAttrs(), params));
    lowered->takeName(function);
    lowered->setSubprogram(function->getSubprogram());
    if (!function->isDeclaration()) {
        lowered->splice(lowered->begin(), function);
        for (unsigned i = 0; i < oldType->getNumParams(); ++i) {
            llvm::Argument* before = function->getArg(i);
            llvm::Argument* after = lowered->getArg(i + shift);
            after->setName(before->getName());
            if (isLarge(layout, before->getType())) {
                readThrough(before, after, before->getType(), layout);
            }
            else {
                before->replaceAllUsesWith(after);
            }
        }
        if (resultByPointer) {
            llvm::Argument* out = lowered->getArg(0);
            out->setName("result");
            std::vector<llvm::ReturnInst*> returns;
            for (llvm::BasicBlock& block : *lowered) {
                if (auto ret = llvm::dyn_cast<llvm::ReturnInst>(block.getTerminator())) {
                    returns.push_back(ret);
                }
            }
            for (llvm::ReturnInst* ret : returns) {
                llvm::IRBuilder<> builder(ret);
                builder.CreateStore(ret->getReturnValue(), out);
                builder.CreateRetVoid();
                ret->eraseFromParent();
            }
        }
    }
    function->replaceAllUsesWith(lowered);
    function->eraseFromParent();
}

// Nothing between `load` and `store` (same block) writes memory, so the bytes the
// load read are still there to copy.
bool unchangedUntil(llvm::LoadInst* load, llvm::StoreInst* store)
{
    if (load->getParent() != store->getParent()) {
        return false;
    }
    for (auto it = std::next(load->getIterator()); &*it != store; ++it) {
        if (it->mayWriteToMemory()) {
            return false;
        }
    }
    return true;
}

}

void lowerLargeAggregates(llvm::Module& module)
{
    const llvm::DataLayout& layout = module.getDataLayout();
    std::vector<llvm::CallInst*> calls;
    std::vector<llvm::Function*> functions;
    for (llvm::Function& function : module) {
        if (!function.isIntrinsic() && needsLowering(layout, function.getFunctionType())) {
            functions.push_back(&function);
        }
        for (llvm::BasicBlock& block : function) {
            for (llvm::Instruction& instruction : block) {
                auto call = llvm::dyn_cast<llvm::CallInst>(&instruction);
                if (call != nullptr && !llvm::isa<llvm::IntrinsicInst>(call) && needsLowering(layout, call->getFunctionType())) {
                    calls.push_back(call);
                }
            }
        }
    }
    for (llvm::CallInst* call : calls) {
        lowerCall(call, layout);
    }
    for (llvm::Function* function : functions) {
        lowerFunction(function, layout);
    }

    std::vector<llvm::StoreInst*> stores;
    for (llvm::Function& function : module) {
        for (llvm::BasicBlock& block : function) {
            for (llvm::Instruction& instruction : block) {
                auto store = llvm::dyn_cast<llvm::StoreInst>(&instruction);
                if (store != nullptr && !store->isVolatile() && isLarge(layout, store->getValueOperand()->getType())) {
                    stores.push_back(store);
                }
            }
        }
    }
    for (llvm::StoreInst* store : stores) {
        llvm::Value* value = store->getValueOperand();
        llvm::Type* type = value->getType();
        uint64_t size = layout.getTypeAllocSize(type).getFixedValue();
        llvm::Align align = store->getAlign();
        llvm::IRBuilder<> builder(store);
        if (auto constant = llvm::dyn_cast<llvm::Constant>(value)) {
            if (constant->isNullValue()) {
                builder.CreateMemSet(store->getPointerOperand(), builder.getInt8(0), size, align);
            }
            else {
                auto global = new llvm::GlobalVariable(module, type, true, llvm::GlobalValue::PrivateLinkage, constant, "aggregate");
                global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                builder.CreateMemCpy(store->getPointerOperand(), align, global, global->getAlign().valueOrOne(), size);
            }
            store->eraseFromParent();
            continue;
        }
        auto load = llvm::dyn_cast<llvm::LoadInst>(value);
        if (load == nullptr || load->isVolatile() || !unchangedUntil(load, store)) {
            continue;
        }
        builder.CreateMemMove(store->getPointerOperand(), align, load->getPointerOperand(), load->getAlign(), size);
        store->eraseFromParent();
        if (load->use_empty()) {
            load->eraseFromParent();
        }
    }
}

}
