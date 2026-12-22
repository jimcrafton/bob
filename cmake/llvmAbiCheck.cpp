#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

int main()
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    llvm::LLVMContext context;
    llvm::Module module("abiCheck", context);
    auto* type = llvm::FunctionType::get(llvm::Type::getVoidTy(context), false);
    auto* function = llvm::Function::Create(type, llvm::Function::ExternalLinkage, "f", module);
    auto* block = llvm::BasicBlock::Create(context, "entry", function);
    llvm::IRBuilder<> builder(block);
    auto* slot = builder.CreateAlloca(builder.getInt32Ty(), nullptr, "slot");
    builder.CreateRetVoid();
    if (slot->getParent() != block || slot->getFunction() != function || slot->getName() != "slot") {
        return 1;
    }
    if (&block->front() != slot || block->getParent() != function) {
        return 2;
    }
    return 0;
}
