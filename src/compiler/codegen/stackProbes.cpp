#include "codeGenerator.h"

#include <llvm/IR/Module.h>

namespace bob::codegen {

void probeStacks(llvm::Module& module, TargetSystem target)
{
    if (!probesStackInCode(target)) {
        return;
    }
    for (llvm::Function& function : module) {
        if (!function.isDeclaration() && !function.hasFnAttribute(llvm::Attribute::Naked)) {
            function.addFnAttr("probe-stack", "inline-asm");
        }
    }
}

}
