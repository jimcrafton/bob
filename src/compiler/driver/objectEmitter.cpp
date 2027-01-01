#include "driver/objectEmitter.h"
#include "driver/phaseTimes.h"

#include "codegen/codeGenerator.h"
#include "codegen/debugInfo.h"

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/MC/MCSubtargetInfo.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Passes/OptimizationLevel.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <memory>
#include <mutex>

namespace bob::driver {

namespace {

void initializeTargets()
{
    static std::once_flag once;
    std::call_once(once, []() {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        // Port and `Cpu` sends are inline asm, which the object streamer parses.
        llvm::InitializeNativeTargetAsmParser();
#ifdef BOB_LLVM_HAS_X86
        LLVMInitializeX86TargetInfo();
        LLVMInitializeX86Target();
        LLVMInitializeX86TargetMC();
        LLVMInitializeX86AsmPrinter();
        LLVMInitializeX86AsmParser();
#endif
    });
}

llvm::CodeGenOptLevel codeGenLevel(int optLevel)
{
    switch (optLevel) {
    case 0:
        return llvm::CodeGenOptLevel::None;
    case 1:
        return llvm::CodeGenOptLevel::Less;
    case 3:
        return llvm::CodeGenOptLevel::Aggressive;
    default:
        return llvm::CodeGenOptLevel::Default;
    }
}

std::unique_ptr<llvm::TargetMachine> createTargetMachine(TargetSystem system, int optLevel, std::string& error,
                                                         const std::string& cpu = "baseline", bool debugInfo = false)
{
    initializeTargets();
    llvm::Triple triple(targetTriple(system));
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, error);
    if (target == nullptr) {
        error = "no LLVM target for " + triple.str() + ": " + error;
        return nullptr;
    }
    std::string cpuName = isX64(system) ? "x86-64" : "apple-m1";
    std::string features;
    if (cpu == "native") {
        cpuName = llvm::sys::getHostCPUName().str();
        for (const auto& feature : llvm::sys::getHostCPUFeatures()) {
            features += (features.empty() ? "" : ",") + std::string(feature.second ? "+" : "-") + feature.first().str();
        }
    }
    else if (cpu != "baseline") {
        cpuName = "x86-64-" + cpu;
    }
    llvm::TargetOptions options;
    // An instruction after a call that never returns (a trap): its return address is on the call's line, where a
    // debugger's stack looks, and not on the next statement's.
    options.TrapUnreachable = debugInfo && optLevel == 0;
    if (system == TargetSystem::linuxGnu) {
        // ld.lld --gc-sections drops whole sections, so each function and variable needs its own.
        options.FunctionSections = true;
        options.DataSections = true;
    }
    std::unique_ptr<llvm::TargetMachine> machine(
        target->createTargetMachine(triple, cpuName, features, options, llvm::Reloc::PIC_, std::nullopt, codeGenLevel(optLevel)));
    if (!machine) {
        error = "could not create a target machine for " + triple.str();
    }
    return machine;
}

void optimize(llvm::Module& module, llvm::TargetMachine& machine, int optLevel)
{
    llvm::LoopAnalysisManager loops;
    llvm::FunctionAnalysisManager functions;
    llvm::CGSCCAnalysisManager cgscc;
    llvm::ModuleAnalysisManager modules;
    llvm::PassBuilder builder(&machine);
    builder.registerModuleAnalyses(modules);
    builder.registerCGSCCAnalyses(cgscc);
    builder.registerFunctionAnalyses(functions);
    builder.registerLoopAnalyses(loops);
    builder.crossRegisterProxies(loops, functions, cgscc, modules);
    llvm::OptimizationLevel level = optLevel == 1 ? llvm::OptimizationLevel::O1
                                    : optLevel == 3 ? llvm::OptimizationLevel::O3
                                                    : llvm::OptimizationLevel::O2;
    llvm::ModulePassManager passes = builder.buildPerModuleDefaultPipeline(level);
    passes.run(module, modules);
}

}

std::string targetDataLayout(TargetSystem target, std::string& error)
{
    std::unique_ptr<llvm::TargetMachine> machine = createTargetMachine(target, 0, error);
    if (!machine) {
        return {};
    }
    return machine->createDataLayout().getStringRepresentation();
}

bool isTargetCpu(const std::string& cpu)
{
    return cpu == "baseline" || cpu == "v2" || cpu == "v3" || cpu == "v4" || cpu == "native";
}

TargetProcessor targetProcessor(TargetSystem target, const std::string& cpu)
{
    TargetProcessor processor;
    std::string error;
    const std::unique_ptr<llvm::TargetMachine> machine = createTargetMachine(target, 0, error, cpu);
    if (!machine) {
        // An LLVM without arm64 builds nothing for macOS, but --check-targets= can check for it: what an M1 has.
        if (!isX64(target)) {
            processor.features = {"hasAes", "hasCrc32", "hasCrc32c", "hasDotProduct", "hasFp16", "hasLse", "hasNeon", "hasSha"};
        }
        return processor;
    }
    const llvm::MCSubtargetInfo& subtarget = machine->getMCSubtargetInfo();
    for (const TargetFeature& feature : targetFeatures) {
        const char* const names = isX64(target) ? feature.x64 : feature.arm64;
        if (names != nullptr && subtarget.checkFeatures(names)) {
            processor.features.insert(feature.message);
        }
    }
    if (isX64(target)) {
        processor.vectorSize = subtarget.checkFeatures("+avx512f") ? 64 : subtarget.checkFeatures("+avx") ? 32 : 16;
    }
    return processor;
}

std::optional<std::string> prepareModule(llvm::Module& module, TargetSystem target)
{
    std::string error;
    std::unique_ptr<llvm::TargetMachine> machine = createTargetMachine(target, 0, error);
    if (!machine) {
        return error;
    }
    module.setTargetTriple(llvm::Triple(targetTriple(target)));
    module.setDataLayout(machine->createDataLayout());
    return std::nullopt;
}

std::optional<std::string> emitObjectFile(llvm::Module& module, TargetSystem target, const std::string& objectPath, int optLevel, const std::string& cpu,
                                          bool debugInfo, bool verifyIr, PhaseTimes* phases)
{
    auto begin = [&](const char* name) {
        if (phases != nullptr) {
            phases->begin(name);
        }
    };
    std::string error;
    std::unique_ptr<llvm::TargetMachine> machine = createTargetMachine(target, optLevel, error, cpu, debugInfo);
    if (!machine) {
        return error;
    }
    module.setTargetTriple(llvm::Triple(targetTriple(target)));
    module.setDataLayout(machine->createDataLayout());

    if (target == TargetSystem::macos) {
        codegen::dropComdats(module);
    }

    if (verifyIr) {
        begin("checking the IR");
        std::string verifyMessage;
        llvm::raw_string_ostream verifyStream(verifyMessage);
        if (llvm::verifyModule(module, &verifyStream)) {
            return "invalid IR: " + verifyMessage;
        }
    }
    if (optLevel > 0) {
        begin("LLVM optimization");
        optimize(module, *machine, optLevel);
        codegen::capMemoryAlignment(module);
    }

    begin("machine code");
    codegen::probeStacks(module, target);
    if (target == TargetSystem::macos) {
        codegen::splitSmallArguments(module);
        if (optLevel == 0) {
            codegen::alignLocalsInCode(module);
        }
    }
    std::error_code ec;
    llvm::raw_fd_ostream out(objectPath, ec, llvm::sys::fs::OF_None);
    if (ec) {
        return "cannot open '" + objectPath + "': " + ec.message();
    }
    llvm::SmallVector<char, 0> object;
    llvm::raw_svector_ostream objectStream(object);
    llvm::legacy::PassManager passes;
    if (machine->addPassesToEmitFile(passes, objectStream, nullptr, llvm::CodeGenFileType::ObjectFile)) {
        return "the target " + std::string(targetTriple(target)) + " cannot emit object files";
    }
    passes.run(module);
    // By what the module has: IR from a file may have been written with -g.
    if (target == TargetSystem::windows && module.debug_compile_units_begin() != module.debug_compile_units_end()) {
        if (llvm::Error failed = codegen::detail::hidePrologues(object)) {
            return "can't read the object of '" + objectPath + "': " + llvm::toString(std::move(failed));
        }
    }
    begin("writing the object");
    out << objectStream.str();
    out.close();
    if (out.has_error()) {
        std::string message = out.error().message();
        out.clear_error();
        return "cannot write '" + objectPath + "': " + message;
    }
    return std::nullopt;
}

std::optional<std::string> emitObjectFromIrFile(const std::string& irPath, TargetSystem target, const std::string& objectPath, int optLevel,
                                                const std::string& cpu, bool debugInfo)
{
    llvm::LLVMContext context;
    llvm::SMDiagnostic diagnostic;
    std::unique_ptr<llvm::Module> module = llvm::parseIRFile(irPath, diagnostic, context);
    if (!module) {
        std::string message;
        llvm::raw_string_ostream stream(message);
        diagnostic.print("bobc", stream, false);
        return message;
    }
    if (std::optional<std::string> error = emitObjectFile(*module, target, objectPath, optLevel, cpu, debugInfo)) {
        return irPath + ": " + *error;
    }
    return std::nullopt;
}

}

namespace bob::driver {

std::optional<std::string> writeStaticLibrary(TargetSystem target, const std::string& libraryPath,
                                              const std::vector<std::pair<std::string, std::string>>& objects)
{
    std::vector<llvm::NewArchiveMember> members;
    for (const auto& [objectPath, memberName] : objects) {
        llvm::Expected<llvm::NewArchiveMember> member = llvm::NewArchiveMember::getFile(objectPath, true);
        if (!member) {
            return "cannot read '" + objectPath + "': " + llvm::toString(member.takeError());
        }
        member->MemberName = memberName;
        members.push_back(std::move(*member));
    }
    const llvm::object::Archive::Kind kind = target == TargetSystem::windows ? llvm::object::Archive::K_COFF
                                            : target == TargetSystem::macos ? llvm::object::Archive::K_DARWIN
                                                                            : llvm::object::Archive::K_GNU;
    if (llvm::Error error = llvm::writeArchive(libraryPath, members, llvm::SymtabWritingMode::NormalSymtab, kind, true, false)) {
        return "cannot write '" + libraryPath + "': " + llvm::toString(std::move(error));
    }
    return std::nullopt;
}

}
