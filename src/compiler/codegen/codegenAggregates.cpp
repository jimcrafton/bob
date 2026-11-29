// Large aggregates (fixed arrays, big records) are emitted as whole values, which
// LLVM's instruction selector can't handle past a few thousand elements (and which
// make SROA slow). Their stores become memory intrinsics instead.

#include "codegenInternal.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>

namespace bob::codegen::detail {

namespace {

constexpr uint64_t largeAggregateBytes = 256;

bool isLarge(const llvm::DataLayout& layout, llvm::Type* type)
{
    return type->isAggregateType() && layout.getTypeAllocSize(type).getFixedValue() >= largeAggregateBytes;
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
