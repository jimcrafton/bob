// I/O ports and processor instructions (design §6.7). Each is a fixed LLVM
// inline asm with its registers named exactly and a memory clobber, so the
// optimiser never moves memory accesses across it, never merges two of them
// and never drops one whose result is unused.

#include "codegenInternal.h"

#include <llvm/IR/InlineAsm.h>

namespace bob::codegen::detail {

namespace {

struct Instruction {
    const char* text;
    const char* constraints;
};

}

llvm::Value* Generator::emitInlineAsm(llvm::Type* result, const char* text, const char* constraints, const std::vector<llvm::Value*>& args)
{
    if (!isX64(shared_.target)) {
        // The analyzer refuses these for arm64. This is compile-time code there of a program for x86-64, compiled
        // with the rest of its unit.
        builder_.CreateCall(trapFunction_, {builder_.getInt32(static_cast<uint32_t>(abi::TrapReason::unreachable))});
        return result->isVoidTy() ? nullptr : llvm::UndefValue::get(result);
    }
    std::vector<llvm::Type*> params;
    for (llvm::Value* arg : args) {
        params.push_back(arg->getType());
    }
    llvm::FunctionType* type = llvm::FunctionType::get(result, params, false);
    llvm::InlineAsm* instruction = llvm::InlineAsm::get(type, text, constraints, true);
    return builder_.CreateCall(type, instruction, args);
}

llvm::Value* Generator::emitHardwareSend(const Node* node, const sema::SendInfo& send)
{
    const Node* receiver = nullptr;
    std::vector<const Node*> arguments;
    if (auto unary = nodeCast<UnarySend>(node)) {
        receiver = unary->receiver;
    }
    else if (auto keyword = nodeCast<KeywordSend>(node)) {
        receiver = keyword->receiver;
        arguments.assign(keyword->arguments.begin(), keyword->arguments.end());
    }
    llvm::Type* i16 = builder_.getInt16Ty();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::Type* i64 = builder_.getInt64Ty();
    const Type* type = sema::canonical(send.operandType);
    // A port number is 0 to: 65535; a wider or signed value outside that traps.
    auto portNumber = [&](llvm::Value* wide) {
        trapIf(builder_.CreateICmpUGT(wide, builder_.getInt64(65535)), abi::TrapReason::valueOutOfRange);
        return builder_.CreateTrunc(wide, i16, "port");
    };
    auto combine = [&](llvm::Value* pair) {
        llvm::Value* low = builder_.CreateZExt(builder_.CreateExtractValue(pair, {0}), i64);
        llvm::Value* high = builder_.CreateZExt(builder_.CreateExtractValue(pair, {1}), i64);
        return builder_.CreateOr(builder_.CreateShl(high, 32), low);
    };
    auto argument = [&](size_t i, unsigned bits) { return emitAs(arguments[i], model_.types.integer(bits, false)); };

    switch (send.kind) {
    case SendKind::portFromInteger: {
        llvm::Value* value = emitAs(receiver, type);
        if (type->bits <= 16 && !type->isSigned) {
            return builder_.CreateZExtOrTrunc(value, i16, "port");
        }
        return portNumber(type->isSigned ? builder_.CreateSExt(value, i64) : builder_.CreateZExtOrTrunc(value, i64));
    }
    case SendKind::portCast:
    case SendKind::portToInteger:
        return emitAs(receiver, type);
    case SendKind::portAdvance: {
        llvm::Value* port = builder_.CreateZExt(emitAs(receiver, type), i64);
        return portNumber(builder_.CreateAdd(port, emitAs(arguments[0], model_.types.int64())));
    }
    case SendKind::portIn: {
        static const Instruction ins[] = {{"inb %dx, %al", "={al},{dx},~{memory}"}, {"inw %dx, %ax", "={ax},{dx},~{memory}"},
                                          {"inl %dx, %eax", "={eax},{dx},~{memory}"}};
        const Instruction& in = ins[type->inner->bits == 8 ? 0 : type->inner->bits == 16 ? 1 : 2];
        return emitInlineAsm(builder_.getIntNTy(type->inner->bits), in.text, in.constraints, {emitAs(receiver, type)});
    }
    case SendKind::portOut: {
        static const Instruction outs[] = {{"outb %al, %dx", "{al},{dx},~{memory}"}, {"outw %ax, %dx", "{ax},{dx},~{memory}"},
                                           {"outl %eax, %dx", "{eax},{dx},~{memory}"}};
        const Instruction& out = outs[type->inner->bits == 8 ? 0 : type->inner->bits == 16 ? 1 : 2];
        llvm::Value* port = emitAs(receiver, type);
        emitInlineAsm(builder_.getVoidTy(), out.text, out.constraints, {emitAs(arguments[0], type->inner), port});
        return nullptr;
    }
    case SendKind::cpuInstruction:
        break;
    case SendKind::interruptEntry:
        // An object's handler: bind (and pin) the receiver, which the stub passes as self.
        if (send.target->isInstance) {
            llvm::Value* object = emitAs(receiver, send.operandType);
            llvm::Value* name = builder_.CreateGlobalString(send.target->selector, "interrupt.name");
            llvm::Type* ptr = builder_.getPtrTy();
            builder_.CreateCall(runtimeFunction("bobInterruptBind", builder_.getVoidTy(), {ptr, ptr, ptr}), {interruptSlot(send.target), object, name});
        }
        return builder_.CreatePtrToInt(interruptStub(send.target), i64);
    default:
        return nullptr;
    }

    const std::string& op = send.op;
    llvm::Type* none = builder_.getVoidTy();
    llvm::StructType* pair = llvm::StructType::get(context_, {i32, i32});
    if (op == "pause" && !isX64(shared_.target)) {
        llvm::FunctionType* type = llvm::FunctionType::get(none, false);
        builder_.CreateCall(type, llvm::InlineAsm::get(type, "yield", "~{memory}", true), {});
        return nullptr;
    }
    if (op == "disableInterrupts" || op == "enableInterrupts" || op == "halt" || op == "pause") {
        const char* text = op == "disableInterrupts" ? "cli" : op == "enableInterrupts" ? "sti" : op == "halt" ? "hlt" : "pause";
        emitInlineAsm(none, text, "~{memory}", {});
        return nullptr;
    }
    if (op == "codeSegment") {
        // The selector an IDT gate needs (design §6.8): the one this code runs in.
        return builder_.CreateZExt(emitInlineAsm(i16, "movw %cs, $0", "=r,~{memory}", {}), i64);
    }
    if (op == "timestamp") {
        return combine(emitInlineAsm(pair, "rdtsc", "={eax},={edx},~{memory}", {}));
    }
    if (op == "cr0" || op == "cr2" || op == "cr3" || op == "cr4") {
        std::string text = "movq %" + op + ", $0";
        return emitInlineAsm(i64, text.c_str(), "=r,~{memory}", {});
    }
    if (op == "cr0:" || op == "cr3:" || op == "cr4:") {
        std::string text = "movq $0, %" + op.substr(0, 3);
        emitInlineAsm(none, text.c_str(), "r,~{memory}", {argument(0, 64)});
        return nullptr;
    }
    if (op == "readMsr:") {
        return combine(emitInlineAsm(pair, "rdmsr", "={eax},={edx},{ecx},~{memory}", {argument(0, 32)}));
    }
    if (op == "writeMsr:value:") {
        llvm::Value* msr = argument(0, 32);
        llvm::Value* value = argument(1, 64);
        llvm::Value* low = builder_.CreateTrunc(value, i32);
        llvm::Value* high = builder_.CreateTrunc(builder_.CreateLShr(value, 32), i32);
        emitInlineAsm(none, "wrmsr", "{ecx},{eax},{edx},~{memory}", {msr, low, high});
        return nullptr;
    }
    if (op == "invalidatePage:") {
        emitInlineAsm(none, "invlpg ($0)", "r,~{memory}", {argument(0, 64)});
        return nullptr;
    }
    if (op == "loadGdt:limit:" || op == "loadIdt:limit:") {
        // The 10-byte pseudo-descriptor: limit (uint16), then base (uint64), unaligned.
        llvm::Value* base = argument(0, 64);
        llvm::Value* limit = argument(1, 16);
        llvm::AllocaInst* descriptor = entryAlloca(llvm::ArrayType::get(builder_.getInt8Ty(), 10), "descriptor");
        builder_.CreateAlignedStore(limit, descriptor, llvm::Align(1));
        builder_.CreateAlignedStore(base, builder_.CreateConstGEP1_32(builder_.getInt8Ty(), descriptor, 2), llvm::Align(1));
        emitInlineAsm(none, op == "loadGdt:limit:" ? "lgdt ($0)" : "lidt ($0)", "r,~{memory}", {descriptor});
        return nullptr;
    }
    if (op == "cpuid:" || op == "cpuid:subleaf:") {
        llvm::Value* leaf = argument(0, 32);
        llvm::Value* subleaf = arguments.size() > 1 ? argument(1, 32) : static_cast<llvm::Value*>(builder_.getInt32(0));
        llvm::StructType* four = llvm::StructType::get(context_, {i32, i32, i32, i32});
        llvm::Value* registers = emitInlineAsm(four, "cpuid", "={eax},={ebx},={ecx},={edx},{eax},{ecx},~{memory}", {leaf, subleaf});
        llvm::Value* result = llvm::UndefValue::get(llvmType(send.resultType));
        for (unsigned i = 0; i < 4; ++i) {
            result = builder_.CreateInsertValue(result, builder_.CreateExtractValue(registers, {i}), {i});
        }
        return result;
    }
    return nullptr;
}

llvm::Function* Generator::interruptStub(const sema::MessageInfo* handler)
{
    std::string name = handler->symbolName + ".interrupt";
    if (llvm::Function* stub = module_->getFunction(name)) {
        return stub;
    }
    llvm::Function* target = functions_.at(handler);
    auto linkage = target->hasLocalLinkage() ? llvm::GlobalValue::InternalLinkage : llvm::GlobalValue::ExternalLinkage;
    llvm::FunctionType* type = llvm::FunctionType::get(builder_.getVoidTy(), false);
    return llvm::Function::Create(type, linkage, name, module_.get());
}

// The object bound to an instance handler (design §6.8 decision 8), defined next to the
// stub in the handler's own module; null until `interruptEntry:` binds one.
llvm::GlobalVariable* Generator::interruptSlot(const sema::MessageInfo* handler)
{
    std::string name = handler->symbolName + ".bound";
    if (llvm::GlobalVariable* slot = module_->getGlobalVariable(name, true)) {
        return slot;
    }
    llvm::Function* target = functions_.at(handler);
    bool local = target->hasLocalLinkage();
    auto slot = new llvm::GlobalVariable(*module_, builder_.getPtrTy(), false,
                                         local ? llvm::GlobalValue::InternalLinkage : llvm::GlobalValue::ExternalLinkage, nullptr, name);
    if (!handler->imported) {
        slot->setInitializer(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
    }
    return slot;
}

// The entry stub of design §6.8: the CPU jumps here with interrupts off and
// [error code,] rip, cs, rflags, rsp, ss on the stack. It saves what the
// Windows x64 ABI lets the handler clobber, calls it as an ordinary function
// (rcx = frame, rdx = error code), restores and returns with iretq.
void Generator::emitInterruptStub(const sema::MessageInfo* handler)
{
    llvm::Function* stub = interruptStub(handler);
    if (!isX64(shared_.target)) {   // as in emitInlineAsm
        llvm::IRBuilderBase::InsertPointGuard guard(builder_);
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", stub));
        builder_.CreateCall(trapFunction_, {builder_.getInt32(static_cast<uint32_t>(abi::TrapReason::unreachable))});
        builder_.CreateUnreachable();
        return;
    }
    stub->addFnAttr(llvm::Attribute::Naked);
    stub->addFnAttr(llvm::Attribute::NoInline);
    stub->addFnAttr(llvm::Attribute::NoUnwind);
    bool errorCode = handler->params.size() == 2;
    // Eight pushes put the CPU's frame (or the error code before it) at 64(%rbp).
    std::string text =
        "pushq %rax\n\tpushq %rcx\n\tpushq %rdx\n\tpushq %r8\n\tpushq %r9\n\tpushq %r10\n\tpushq %r11\n\tpushq %rbp\n\t"
        "movq %rsp, %rbp\n\tsubq $$96, %rsp\n\tandq $$-16, %rsp\n\t";
    for (int i = 0; i < 6; ++i) {
        text += "movaps %xmm" + std::to_string(i) + ", " + std::to_string(i * 16) + "(%rsp)\n\t";
    }
    text += "cld\n\t";
    // An object's handler takes self first (rcx, from its slot), shifting the rest along.
    bool bound = handler->isInstance;
    if (bound) {
        text += errorCode ? "movq 64(%rbp), %r8\n\tleaq 72(%rbp), %rdx\n\t" : "leaq 64(%rbp), %rdx\n\t";
        text += "movq ${1:P}(%rip), %rcx\n\t";
    }
    else {
        text += errorCode ? "movq 64(%rbp), %rdx\n\tleaq 72(%rbp), %rcx\n\t" : "leaq 64(%rbp), %rcx\n\t";
    }
    text += "subq $$32, %rsp\n\tcallq ${0:P}\n\taddq $$32, %rsp\n\t";
    for (int i = 0; i < 6; ++i) {
        text += "movaps " + std::to_string(i * 16) + "(%rsp), %xmm" + std::to_string(i) + "\n\t";
    }
    text += "movq %rbp, %rsp\n\tpopq %rbp\n\tpopq %r11\n\tpopq %r10\n\tpopq %r9\n\tpopq %r8\n\tpopq %rdx\n\tpopq %rcx\n\tpopq %rax\n\t";
    text += errorCode ? "addq $$8, %rsp\n\tiretq" : "iretq";

    llvm::IRBuilderBase::InsertPointGuard guard(builder_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", stub));
    llvm::Function* target = functions_.at(handler);
    if (bound) {
        llvm::GlobalVariable* slot = interruptSlot(handler);
        llvm::FunctionType* asmType = llvm::FunctionType::get(builder_.getVoidTy(), {target->getType(), slot->getType()}, false);
        builder_.CreateCall(asmType, llvm::InlineAsm::get(asmType, text, "i,i,~{memory}", true), {target, slot});
    }
    else {
        llvm::FunctionType* asmType = llvm::FunctionType::get(builder_.getVoidTy(), {target->getType()}, false);
        builder_.CreateCall(asmType, llvm::InlineAsm::get(asmType, text, "i,~{memory}", true), {target});
    }
    builder_.CreateUnreachable();
}

// Signatures in abi.h. Defaults: no pages (allocation traps "out of memory"),
// output thrown away, and halt returns so the runtime stops the processor.
void Generator::emitPlatformHooks()
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i64 = builder_.getInt64Ty();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::Type* voidType = builder_.getVoidTy();
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    llvm::Function* savedFunction = function_;

    auto hook = [&](const char* selector) -> llvm::Function* {
        auto found = model_.platform.bySelector.find(selector);
        if (found == model_.platform.bySelector.end() || functions_.count(found->second) == 0) {
            return nullptr;
        }
        return functions_.at(found->second);
    };
    auto define = [&](const char* name, llvm::Type* result, std::vector<llvm::Type*> params) {
        llvm::Function* entry =
            llvm::Function::Create(llvm::FunctionType::get(result, params, false), llvm::GlobalValue::ExternalLinkage, name, module_.get());
        function_ = entry;
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", entry));
        return entry;
    };

    llvm::Function* entry = define(abi::platformAllocatePagesSymbol, ptr, {i64});
    if (llvm::Function* body = hook("allocatePages:")) {
        builder_.CreateRet(builder_.CreateCall(body, {entry->getArg(0)}));
    }
    else {
        builder_.CreateRet(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
    }

    entry = define(abi::platformFreePagesSymbol, voidType, {ptr, i64});
    if (llvm::Function* body = hook("freePages:count:")) {
        builder_.CreateCall(body, {entry->getArg(0), entry->getArg(1)});
    }
    builder_.CreateRetVoid();

    entry = define(abi::platformWriteSymbol, voidType, {i32, ptr, i64});
    if (llvm::Function* body = hook("write:stream:")) {
        llvm::Type* sliceType = llvm::StructType::get(context_, {ptr, i64});
        llvm::Value* slice = llvm::UndefValue::get(sliceType);
        slice = builder_.CreateInsertValue(slice, entry->getArg(1), {0});
        slice = builder_.CreateInsertValue(slice, entry->getArg(2), {1});
        builder_.CreateCall(body, {slice, entry->getArg(0)});
    }
    builder_.CreateRetVoid();

    entry = define(abi::platformHaltSymbol, voidType, {i32});
    if (llvm::Function* body = hook("halt:")) {
        builder_.CreateCall(body, {entry->getArg(0)});
    }
    builder_.CreateRetVoid();

    define(abi::platformNanosecondsSymbol, i64, {});
    if (llvm::Function* body = hook("nanoseconds")) {
        builder_.CreateRet(builder_.CreateCall(body, {}));
    }
    else {
        llvm::Function* counter = llvm::Intrinsic::getOrInsertDeclaration(module_.get(), llvm::Intrinsic::readcyclecounter);
        builder_.CreateRet(builder_.CreateCall(counter, {}));
    }

    function_ = savedFunction;
    builder_.restoreIP(savedPoint);
}

}
