// An array that's the only reference to its buffer stays so until something shares it, so in a loop that writes its
// elements one check is enough (docs/semantics.md "Containers"). Each function gets a flag for each array variable it
// writes elements of: set after a check, and cleared by whatever might count a reference to the array or put another
// in the variable. LLVM then takes the first pass of such a loop out, and the check and the reads of the array's
// header with it.

#include "codeGenerator.h"

#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>

#include <algorithm>
#include <vector>

namespace bob::codegen {

namespace {

// A write's check (Generator::uniqueArrayData): the call that copies a shared array, off the usual path.
struct Check {
    llvm::CallInst* copy = nullptr;
    llvm::BranchInst* branch = nullptr;   // to after the check, or to the copy
    llvm::LoadInst* references = nullptr;
};

llvm::Function* namedCallee(const llvm::CallBase* call)
{
    return call->getCalledFunction();
}

bool isElementAccess(const llvm::Instruction& instruction)
{
    return instruction.getMetadata(llvm::LLVMContext::MD_tbaa) != nullptr;
}

// Whether running it leaves an unshared array in `variable` unshared, and there.
bool keepsUnique(const llvm::Instruction& instruction, const llvm::Value* variable)
{
    auto isOtherLocal = [&](const llvm::Value* address) {
        const llvm::Value* object = llvm::getUnderlyingObject(address);
        return llvm::isa<llvm::AllocaInst>(object) && object != variable;
    };
    if (auto store = llvm::dyn_cast<llvm::StoreInst>(&instruction)) {
        return isElementAccess(instruction) || isOtherLocal(store->getPointerOperand());
    }
    if (auto memory = llvm::dyn_cast<llvm::MemIntrinsic>(&instruction)) {
        return isOtherLocal(memory->getDest());
    }
    if (llvm::isa<llvm::IntrinsicInst>(instruction)) {
        return !instruction.mayWriteToMemory() || llvm::cast<llvm::IntrinsicInst>(instruction).isAssumeLikeIntrinsic();
    }
    if (auto call = llvm::dyn_cast<llvm::CallBase>(&instruction)) {
        const llvm::Function* callee = namedCallee(call);
        if (callee == nullptr) {
            return false;
        }
        const llvm::StringRef name = callee->getName();
        return name == "bobRuntimeTrap" || name == "bobStringCompare" || name == "bobStringEquals" ||
               call->getMetadata(stringCountKind) != nullptr;
    }
    return !instruction.mayWriteToMemory();
}

void checkOnce(llvm::Function& function, llvm::Value* variable, const std::vector<Check>& checks)
{
    std::vector<llvm::Instruction*> sharing;
    for (llvm::Instruction& instruction : llvm::instructions(function)) {
        if (!instruction.isTerminator() && !keepsUnique(instruction, variable)) {
            sharing.push_back(&instruction);
        }
    }
    llvm::IRBuilder<> builder(&*function.getEntryBlock().getFirstInsertionPt());
    llvm::AllocaInst* known = builder.CreateAlloca(builder.getInt1Ty(), nullptr, "array.known");
    builder.CreateStore(builder.getFalse(), known);
    for (llvm::Instruction* instruction : sharing) {
        builder.SetInsertPoint(instruction->getNextNode());
        builder.CreateStore(builder.getFalse(), known);
    }
    for (const Check& check : checks) {
        llvm::BasicBlock* unique = check.branch->getSuccessor(0);
        llvm::BasicBlock* before = check.references->getParent();
        llvm::PHINode* data = &*unique->phis().begin();
        auto* elements = llvm::cast<llvm::Instruction>(data->getIncomingValueForBlock(before));
        elements->moveBefore(check.references->getIterator());
        llvm::BasicBlock* test = llvm::SplitBlock(before, check.references->getIterator());
        test->setName("array.check");
        before->getTerminator()->eraseFromParent();
        builder.SetInsertPoint(before);
        builder.CreateCondBr(builder.CreateLoad(builder.getInt1Ty(), known), unique, test);
        data->addIncoming(elements, before);
        builder.SetInsertPoint(&*unique->getFirstInsertionPt());
        builder.CreateStore(builder.getTrue(), known);
    }
}

}

void checkArraysOnce(llvm::Module& module)
{
    llvm::Function* makeUnique = module.getFunction("bobArrayMakeUnique");
    if (makeUnique == nullptr) {
        return;
    }
    // In the order of the functions and instructions, so that the code is the same each time.
    for (llvm::Function& function : module) {
        std::vector<std::pair<llvm::Value*, std::vector<Check>>> variables;
        for (llvm::Instruction& instruction : llvm::instructions(function)) {
            auto* copy = llvm::dyn_cast<llvm::CallInst>(&instruction);
            if (copy == nullptr || copy->getCalledFunction() != makeUnique || !copy->hasFnAttr(llvm::Attribute::Cold)) {
                continue;
            }
            llvm::Value* variable = copy->getArgOperand(0);
            if (!llvm::isa<llvm::Argument>(variable) && !llvm::isa<llvm::AllocaInst>(variable)) {
                continue;
            }
            Check check;
            check.copy = copy;
            check.branch = llvm::cast<llvm::BranchInst>(copy->getParent()->getSinglePredecessor()->getTerminator());
            auto* compare = llvm::cast<llvm::Instruction>(check.branch->getCondition());
            check.references = llvm::cast<llvm::LoadInst>(llvm::cast<llvm::Instruction>(compare->getOperand(0))->getOperand(0));
            auto found = std::find_if(variables.begin(), variables.end(), [&](const auto& entry) { return entry.first == variable; });
            if (found == variables.end()) {
                variables.push_back({variable, {}});
                found = variables.end() - 1;
            }
            found->second.push_back(check);
        }
        for (const auto& [variable, checks] : variables) {
            checkOnce(function, variable, checks);
        }
    }
}

}
