// Works around two mistakes of LLVM 23.1 on Apple's arm64 (docs/porting.md §3.4).
//
// splitSmallArguments: a function that stores an argument in a variable may use the argument's stack slot as the
// variable. For a record the slot is its first field's, and there a field under 32 bits has a slot of 4 bytes: when
// that's also the record's size, as for two int16, SelectionDAG takes it for all of them, and drops the store. A
// record stored field by field isn't mistaken so.
//
// alignLocalsInCode: a variable aligned past 16 bytes makes LLVM align the whole frame. At -O0 a call may then need all
// the registers, and one more to reach a place far in the frame, and the slot to save one in is itself too far away:
// "Incomplete scavenging after 2nd pass", which ends the process. So such a variable gets more room, and code finds the
// aligned address in it.

#include "codeGenerator.h"

#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/DebugProgramInstruction.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>

#include <vector>

namespace bob::codegen {

namespace {

constexpr uint64_t stackSlotBytes = 4;

// Stores each scalar in `value`, whose `path` leads to a part of `type` that starts at `offset`.
void storeScalars(llvm::IRBuilder<>& builder, const llvm::DataLayout& layout, llvm::StoreInst* store, llvm::Type* type, std::vector<unsigned>& path, uint64_t offset)
{
    if (auto* structure = llvm::dyn_cast<llvm::StructType>(type)) {
        for (unsigned i = 0; i < structure->getNumElements(); ++i) {
            path.push_back(i);
            storeScalars(builder, layout, store, structure->getElementType(i), path, offset + layout.getStructLayout(structure)->getElementOffset(i).getFixedValue());
            path.pop_back();
        }
        return;
    }
    if (auto* array = llvm::dyn_cast<llvm::ArrayType>(type)) {
        for (unsigned i = 0; i < array->getNumElements(); ++i) {
            path.push_back(i);
            storeScalars(builder, layout, store, array->getElementType(), path, offset + i * layout.getTypeAllocSize(array->getElementType()).getFixedValue());
            path.pop_back();
        }
        return;
    }
    llvm::Value* address = builder.CreateConstInBoundsGEP1_64(builder.getInt8Ty(), store->getPointerOperand(), offset);
    builder.CreateAlignedStore(builder.CreateExtractValue(store->getValueOperand(), path), address, llvm::commonAlignment(store->getAlign(), offset), store->isVolatile());
}

}

void alignLocalsInCode(llvm::Module& module)
{
    constexpr uint64_t stackAlignment = 16;
    const llvm::DataLayout& layout = module.getDataLayout();
    for (llvm::Function& function : module) {
        std::vector<llvm::AllocaInst*> locals;
        for (llvm::BasicBlock& block : function) {
            for (llvm::Instruction& instruction : block) {
                if (auto* local = llvm::dyn_cast<llvm::AllocaInst>(&instruction); local != nullptr && local->isStaticAlloca() && local->getAlign().value() > stackAlignment) {
                    locals.push_back(local);
                }
            }
        }
        for (llvm::AllocaInst* local : locals) {
            const uint64_t align = local->getAlign().value();
            const uint64_t size = local->getAllocationSize(layout)->getFixedValue();
            llvm::IRBuilder<> builder(&function.getEntryBlock().front());
            llvm::AllocaInst* room = builder.CreateAlloca(llvm::ArrayType::get(builder.getInt8Ty(), size + align - stackAlignment), nullptr, local->getName() + ".room");
            room->setAlignment(llvm::Align(stackAlignment));
            builder.SetInsertPoint(&*function.getEntryBlock().getFirstNonPHIOrDbgOrAlloca());   // before any use
            llvm::Value* end = builder.CreateConstInBoundsGEP1_64(builder.getInt8Ty(), room, align - stackAlignment);
            llvm::Value* aligned = builder.CreateIntrinsic(llvm::Intrinsic::ptrmask, {end->getType(), builder.getInt64Ty()}, {end, builder.getInt64(~(align - 1))});
            // A debugger does the same sum, from the room's place in the frame.
            using namespace llvm::dwarf;
            llvm::SmallVector<llvm::DbgVariableRecord*> records;
            llvm::findDbgUsers(local, records);
            for (llvm::DbgVariableRecord* record : records) {
                record->replaceVariableLocationOp(local, room);
                llvm::SmallVector<uint64_t> sum{DW_OP_plus_uconst, align - stackAlignment, DW_OP_constu, ~(align - 1), DW_OP_and};
                record->setExpression(llvm::DIExpression::prependOpcodes(record->getExpression(), sum));
            }
            aligned->takeName(local);
            local->replaceAllUsesWith(aligned);
            local->eraseFromParent();
        }
    }
}

void splitSmallArguments(llvm::Module& module)
{
    const llvm::DataLayout& layout = module.getDataLayout();
    std::vector<llvm::StoreInst*> stores;
    for (llvm::Function& function : module) {
        if (function.isDeclaration()) {
            continue;
        }
        for (llvm::Argument& argument : function.args()) {
            if (!argument.getType()->isAggregateType() || layout.getTypeAllocSize(argument.getType()).getFixedValue() != stackSlotBytes) {
                continue;
            }
            for (llvm::User* user : argument.users()) {
                if (auto* store = llvm::dyn_cast<llvm::StoreInst>(user)) {
                    stores.push_back(store);
                }
            }
        }
    }
    for (llvm::StoreInst* store : stores) {
        llvm::IRBuilder<> builder(store);
        std::vector<unsigned> path;
        storeScalars(builder, layout, store, store->getValueOperand()->getType(), path, 0);
        store->eraseFromParent();
    }
}

}
