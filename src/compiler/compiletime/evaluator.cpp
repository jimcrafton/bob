#include "compiletime/evaluator.h"

#include "abi.h"
#include "analyzer.h"
#include "bobRuntime.h"
#include "codegen/codeGenerator.h"
#include "hostedRuntime.h"
#include "layout.h"
#include "objectModel.h"

#include <llvm/ExecutionEngine/Orc/ExecutionUtils.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>

#include <cstring>
#include <map>
#include <optional>
#include <set>

namespace bob::compiletime {

namespace {

using sema::CompileTimeItem;
using sema::ConstValue;
using sema::Type;
using sema::TypeKind;

// Compile-time code that runs longer than this is stopped (an endless loop).
constexpr uint32_t timeoutMilliseconds = 20000;

const char* trapText(int32_t reason)
{
    switch (static_cast<abi::TrapReason>(reason)) {
    case abi::TrapReason::integerOverflow:
        return "integer overflow";
    case abi::TrapReason::divideByZero:
        return "division by zero";
    case abi::TrapReason::conversionOutOfRange:
        return "conversion out of range";
    case abi::TrapReason::shiftOutOfRange:
        return "shift amount out of range";
    case abi::TrapReason::valueOutOfRange:
        return "value out of range";
    case abi::TrapReason::ordinalOutOfRange:
        return "no next or previous member";
    case abi::TrapReason::indexOutOfRange:
        return "index out of range";
    case abi::TrapReason::keyNotFound:
        return "key not found";
    case abi::TrapReason::outOfMemory:
        return "out of memory";
    case abi::TrapReason::doesNotUnderstand:
        return "message not understood";
    case abi::TrapReason::changedWhileSorted:
        return "changed an array while it was being sorted";
    case abi::TrapReason::linkedLater:
        return "a call to a C function that only the final program links in";
    default:
        return "runtime trap";
    }
}

// The JIT compiles the whole unit, so every C function it imports has to resolve,
// even when the code being run never calls it. Those that neither the runtime nor an
// imported module's library supplies come from objects or libraries given to the
// final link: each stands in as a function that stops the evaluation and names itself.
// So do an imported bob DLL's symbols (`bob.M.…`, `class.M.…`): its code runs against
// bobrt.dll, so the JIT doesn't load it. So do those of a module whose library isn't there, which `--make`
// may still be compiling, and those of a module built for another system than bobc runs on (design §11.7,
// LD5), its data included: a class there answers every send with the same stop.
class LinkedLaterGenerator : public llvm::orc::DefinitionGenerator {
public:
    LinkedLaterGenerator(llvm::orc::LLJIT& jit, std::set<std::string> imports, std::vector<std::string> prefixes, std::set<std::string> otherTargetData, uint64_t largestObject)
        : jit_(jit), imports_(std::move(imports)), prefixes_(std::move(prefixes)), otherTargetData_(std::move(otherTargetData)), largestObject_(largestObject)
    {
    }

    llvm::Error tryToGenerate(llvm::orc::LookupState&, llvm::orc::LookupKind, llvm::orc::JITDylib& dylib, llvm::orc::JITDylibLookupFlags,
                              const llvm::orc::SymbolLookupSet& symbols) override
    {
        auto context = std::make_unique<llvm::LLVMContext>();
        auto module = std::make_unique<llvm::Module>("linkedLater", *context);
        module->setDataLayout(jit_.getDataLayout());
        llvm::IRBuilder<> builder(*context);
        llvm::Type* ptr = builder.getPtrTy();
        llvm::FunctionCallee report =
            module->getOrInsertFunction("bobCompileTimeUnavailable", llvm::FunctionType::get(builder.getVoidTy(), {ptr}, false));
        bool any = false;
        for (const auto& [name, flags] : symbols) {
            std::string symbol = (*name).str();
            // As generated code names it: Mach-O has an underscore before every symbol.
            if (const char prefix = jit_.getDataLayout().getGlobalPrefix(); prefix != '\0' && !symbol.empty() && symbol.front() == prefix) {
                symbol.erase(0, 1);
            }
            bool fromModule = false;
            for (const std::string& prefix : prefixes_) {
                fromModule = fromModule || llvm::StringRef(symbol).starts_with(prefix);
            }
            if (imports_.count(symbol) == 0 && !fromModule) {
                continue;
            }
            const bool isData = otherTargetData_.count(symbol) != 0;
            auto stub = llvm::Function::Create(llvm::FunctionType::get(builder.getVoidTy(), false),
                                               isData ? llvm::GlobalValue::PrivateLinkage : llvm::GlobalValue::ExternalLinkage,
                                               isData ? symbol + ".unavailable" : symbol, module.get());
            builder.SetInsertPoint(llvm::BasicBlock::Create(*context, "entry", stub));
            builder.CreateCall(report, {builder.CreateGlobalString(symbol, "name")});
            builder.CreateUnreachable();
            if (isData) {
                addData(*module, symbol, stub);
            }
            any = true;
        }
        if (!any) {
            return llvm::Error::success();
        }
        return jit_.addIRModule(dylib, llvm::orc::ThreadSafeModule(std::move(module), std::move(context)));
    }

private:
    // What a class's global holds (BobClass, objectModel.h) with nothing in it but `stub` for each message it may be
    // sent, and room in its objects for any class's fields, which constructing one sets first. Any other data is zeros.
    void addData(llvm::Module& module, const std::string& symbol, llvm::Function* stub) const
    {
        constexpr size_t slots = 1024;
        llvm::LLVMContext& context = module.getContext();
        llvm::Type* ptr = llvm::PointerType::get(context, 0);
        const std::vector<llvm::Constant*> stubs(slots, stub);
        llvm::ArrayType* tableType = llvm::ArrayType::get(ptr, slots);
        llvm::Constant* table = llvm::ConstantArray::get(tableType, stubs);
        auto classTable = new llvm::GlobalVariable(module, tableType, true, llvm::GlobalValue::PrivateLinkage, table, symbol + ".table");
        static_assert(offsetof(BobClass, classTable) + sizeof(void*) == sizeof(BobClass), "the vtable follows the class table");
        std::vector<uint64_t> before(offsetof(BobClass, classTable) / 8);
        before[offsetof(BobClass, instanceSize) / 8] = largestObject_;
        llvm::Constant* fixed = llvm::ConstantDataArray::get(context, before);
        llvm::StructType* type = llvm::StructType::get(context, {fixed->getType(), ptr, tableType});
        llvm::Constant* value = llvm::StringRef(symbol).starts_with("class.")
                                    ? llvm::ConstantStruct::get(type, {fixed, classTable, table})
                                    : llvm::Constant::getNullValue(type);
        new llvm::GlobalVariable(module, type, false, llvm::GlobalValue::ExternalLinkage, value, symbol);
    }

    llvm::orc::LLJIT& jit_;
    std::set<std::string> imports_;
    std::vector<std::string> prefixes_;
    std::set<std::string> otherTargetData_;
    uint64_t largestObject_ = 0;
};

// A bare literal (`@[constant] WM_PAINT := 15;`) is its own value, so it needs no JIT
// run. Generated bindings have hundreds of these, and each run compiles the whole unit.
// The bits are laid out as readValue would read them back.
std::optional<ConstValue> literalValue(const ast::Node* node, const Type* type)
{
    if (node == nullptr || type == nullptr) {
        return std::nullopt;
    }
    const Type* target = sema::canonical(type);
    ConstValue value;
    value.type = target;
    if (auto integer = ast::nodeCast<ast::IntegerLiteral>(node)) {
        if (target->kind == TypeKind::integer) {
            value.bits = integer->negative ? 0 - integer->value : integer->value;
            if (target->bits < 64) {
                value.bits &= (uint64_t{1} << target->bits) - 1;
            }
            return value;
        }
        if (target->kind == TypeKind::real) {
            value.real = integer->negative ? -static_cast<double>(integer->value) : static_cast<double>(integer->value);
            if (target->bits == 32) {
                value.real = static_cast<float>(value.real);
            }
            return value;
        }
        return std::nullopt;
    }
    if (auto real = ast::nodeCast<ast::RealLiteral>(node); real != nullptr && target->kind == TypeKind::real) {
        value.real = target->bits == 32 ? static_cast<double>(static_cast<float>(real->value)) : real->value;
        return value;
    }
    if (auto boolean = ast::nodeCast<ast::BoolLiteral>(node); boolean != nullptr && target->kind == TypeKind::boolType) {
        value.bits = boolean->value ? 1 : 0;
        return value;
    }
    if (auto character = ast::nodeCast<ast::CharLiteral>(node); character != nullptr && target->kind == TypeKind::character) {
        value.bits = character->codepoint;
        return value;
    }
    if (auto text = ast::nodeCast<ast::StringLiteral>(node); text != nullptr && target->kind == TypeKind::string) {
        value.text = text->value;
        return value;
    }
    return std::nullopt;
}

// Reads a value of `type` that generated code stored at `address` (host memory,
// laid out as on the target: little-endian, with the same sizes and
// alignments on every system).
ConstValue readValue(const uint8_t* address, const Type* type)
{
    type = sema::canonical(type);
    ConstValue value;
    value.type = type;
    switch (type->kind) {
    case TypeKind::boolType:
        value.bits = *address != 0 ? 1 : 0;
        break;
    case TypeKind::integer:
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::character:
        std::memcpy(&value.bits, address, sema::sizeOf(type));
        break;
    case TypeKind::real:
        if (type->bits == 32) {
            float f = 0;
            std::memcpy(&f, address, 4);
            value.real = f;
        }
        else {
            std::memcpy(&value.real, address, 8);
        }
        break;
    case TypeKind::string: {
        const auto* s = reinterpret_cast<const BobStr*>(address);
        if (bobStrCount(s) != 0) {
            value.text.assign(reinterpret_cast<const char*>(bobStrBytes(s)), static_cast<size_t>(bobStrCount(s)));
        }
        break;
    }
    case TypeKind::record:
        for (size_t i = 0; i < type->record->fields.size(); ++i) {
            const sema::FieldInfo& field = type->record->fields[i];
            ConstValue element = readValue(address + sema::fieldOffset(type->record, i), field.type);
            if (field.bitWidth != 0) {
                // The unit's bits for this field, sign-extended as the type says, kept to its width.
                unsigned total = sema::canonical(field.type)->bits;
                uint64_t up = element.bits << (64 - field.bitOffset - field.bitWidth);
                uint64_t down = sema::canonical(field.type)->isSigned ? static_cast<uint64_t>(static_cast<int64_t>(up) >> (64 - field.bitWidth))
                                                                       : up >> (64 - field.bitWidth);
                element.bits = total < 64 ? down & ((uint64_t{1} << total) - 1) : down;
            }
            value.elements.push_back(std::move(element));
        }
        break;
    case TypeKind::payloadEnum: {
        std::memcpy(&value.bits, address, type->bits / 8);
        const Type* payload = type->enumInfo->members[static_cast<size_t>(value.bits)].payload;
        if (payload != nullptr) {
            value.elements.push_back(readValue(address + sema::payloadOffset(type), payload));
        }
        break;
    }
    case TypeKind::fixedArray:
        for (uint64_t i = 0; i < type->count; ++i) {
            value.elements.push_back(readValue(address + i * sema::sizeOf(type->inner), type->inner));
        }
        break;
    case TypeKind::optional:
        value.present = *address != 0;
        if (value.present) {
            uint64_t offset = std::max<uint64_t>(1, sema::alignmentOf(type->inner));
            value.elements.push_back(readValue(address + offset, type->inner));
        }
        break;
    case TypeKind::array: {
        const auto* array = *reinterpret_cast<BobArray* const*>(address);
        if (array != nullptr) {
            const uint8_t* data = reinterpret_cast<const uint8_t*>(array) + abi::arrayDataOffset;
            for (uint64_t i = 0; i < array->count; ++i) {
                value.elements.push_back(readValue(data + i * sema::sizeOf(type->inner), type->inner));
            }
        }
        break;
    }
    case TypeKind::set:
        if (sema::isBitSet(type)) {
            std::memcpy(&value.bits, address, sema::sizeOf(type));
            break;
        }
        [[fallthrough]];
    case TypeKind::dictionary:
    case TypeKind::hashtable: {
        void* table = *reinterpret_cast<void* const*>(address);
        bool isSet = type->kind == TypeKind::set;
        const Type* keyType = isSet ? type->inner : type->key;
        for (int64_t i = bobTableNext(table, 0); i >= 0; i = bobTableNext(table, i + 1)) {
            ConstValue key = readValue(static_cast<const uint8_t*>(bobTableKeyAt(table, i)), keyType);
            if (isSet) {
                value.elements.push_back(key);
            }
            else {
                value.entries.push_back({key, readValue(static_cast<const uint8_t*>(bobTableValueAt(table, i)), type->inner)});
            }
        }
        break;
    }
    default:
        break;
    }
    return value;
}

class Evaluator {
public:
    Evaluator(const ast::Unit* unit, sema::SemanticModel& model, DiagnosticEngine& diagnostics, TargetSystem target, bool verifyIr, bool skipsModules = false)
        : unit_(unit), model_(model), diagnostics_(diagnostics), target_(target), verifyIr_(verifyIr), skipsModules_(skipsModules)
    {
    }

    bool run()
    {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();
        for (const auto& item : model_.compileTimeItems) {
            if (!item->isUnused && !evaluate(item.get())) {
                return false;
            }
        }
        return true;
    }

    size_t skippedCount() const { return skipped_.size(); }

private:
    // Constants and nested compile-time expressions that the item's code can
    // reach: its own references, and those of every message it may call and
    // every class it may construct (vtable and protocol sends: every
    // implementation of the selector).
    std::vector<CompileTimeItem*> dependencies(const CompileTimeItem* item)
    {
        std::set<const sema::MessageInfo*> seen;
        std::set<const sema::ClassInfo*> classes;
        std::vector<const sema::MessageInfo*> pending{item->context};
        std::vector<CompileTimeItem*> result;
        auto addClass = [&](const sema::ClassInfo* info) {
            for (const sema::ClassInfo* c = info; c != nullptr; c = c->superclass) {
                if (!classes.insert(c).second) {
                    continue;
                }
                addModule(c->origin.module);
                pending.push_back(c->initializer);
                pending.push_back(c->initMessage);
                for (const sema::FieldInfo& field : c->fields) {
                    if (field.constructsDefault && field.type->classInfo != nullptr) {
                        pending.push_back(field.type->classInfo->initializer);
                        pending.push_back(field.type->classInfo->initMessage);
                    }
                }
            }
        };
        while (!pending.empty()) {
            const sema::MessageInfo* message = pending.back();
            pending.pop_back();
            if (message == nullptr || !seen.insert(message).second) {
                continue;
            }
            addModule(message->origin.module != nullptr ? message->origin.module
                      : message->owner != nullptr       ? message->owner->origin.module
                                                        : nullptr);
            for (sema::ConstantInfo* constant : message->constantsUsed) {
                result.push_back(constant->item);
            }
            for (CompileTimeItem* nested : message->itemsUsed) {
                if (nested != item && !nested->isUnused) {
                    result.push_back(nested);
                }
            }
            for (const sema::MessageInfo* target : message->calls) {
                pending.push_back(target);
                if (target->isInstance || target->self != nullptr) {
                    for (const auto& other : model_.messages) {
                        if (other->isInstance == target->isInstance && other->selector == target->selector) {
                            pending.push_back(other.get());
                        }
                    }
                }
            }
            for (const sema::ClassInfo* info : message->constructs) {
                addClass(info);
            }
        }
        return result;
    }

    void addModule(const sema::ModuleInfo* module)
    {
        // The core is part of the compiler.
        if (module == nullptr || model_.moduleNamed(module->name) != module) {
            return;
        }
        model_.modulesRun.insert(module->name);
        for (const auto& [name, fingerprint] : module->dependencies) {
            model_.modulesRun.insert(name);
        }
    }

    std::string describe(const CompileTimeItem* item) const
    {
        for (const auto& constant : model_.constants) {
            if (constant->item == item) {
                return "constant '" + constant->name + "'";
            }
        }
        return item->kind == CompileTimeItem::Kind::block ? "this compile-time block" : "this compile-time expression";
    }

    bool evaluate(CompileTimeItem* item)
    {
        if (item->evaluated) {
            return true;
        }
        int& state = state_[item];
        if (state == 1) {
            diagnostics_.error(item->node->range, "compiletime.cycle", describe(item) + " needs its own value to be computed");
            return false;
        }
        if (state == 3) {
            return false;
        }
        state = 1;
        for (CompileTimeItem* dependency : dependencies(item)) {
            if (dependency != nullptr && !evaluate(dependency)) {
                state = 3;
                return false;
            }
            if (dependency == nullptr || skipped_.count(dependency) != 0) {
                skipped_.insert(item);
            }
        }
        bool ok = skipped_.count(item) != 0 || execute(item);
        state = ok ? 2 : 3;
        item->evaluated = ok;
        return ok;
    }

    bool fail(const CompileTimeItem* item, const std::string& message)
    {
        diagnostics_.error(item->node->range, "compiletime.failed", "couldn't run " + describe(item) + ": " + message);
        return false;
    }

    // The imported module a generated symbol belongs to (`bob.core.io.…` is core.io's, not core's), or null.
    const sema::ModuleInfo* ownerOf(llvm::StringRef symbol) const
    {
        const sema::ModuleInfo* owner = nullptr;
        for (const auto& module : model_.modules) {
            const bool isIts = symbol.starts_with("bob." + module->name + ".") || symbol.starts_with("class." + module->name + ".");
            if (isIts && (owner == nullptr || module->name.size() > owner->name.size())) {
                owner = module.get();
            }
        }
        return owner;
    }

    bool execute(CompileTimeItem* item)
    {
        if (item->kind != CompileTimeItem::Kind::block) {
            if (std::optional<ConstValue> literal = literalValue(item->code, item->type)) {
                model_.constValues.push_back(std::make_unique<ConstValue>(std::move(*literal)));
                item->value = model_.constValues.back().get();
                return true;
            }
        }
        if (stopped_) {
            return false;   // the item that did it is reported
        }
        auto jit = llvm::orc::LLJITBuilder().create();
        if (!jit) {
            return fail(item, llvm::toString(jit.takeError()));
        }
        llvm::orc::SymbolMap symbols;
        for (const hosted::Symbol& symbol : hosted::runtimeSymbols()) {
            symbols[(*jit)->mangleAndIntern(symbol.name)] = {llvm::orc::ExecutorAddr::fromPtr(symbol.address), llvm::JITSymbolFlags::Exported};
        }
        if (llvm::Error error = (*jit)->getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(symbols)))) {
            return fail(item, llvm::toString(std::move(error)));
        }
        if (!skipsModules_ && needsMissingLibrary(model_, target_)) {
            return fail(item, "it runs code of an imported module that has an interface but no compiled code next to it");
        }
        // Compile-time code may call into imported modules: load their code too.
        for (const auto& module : model_.modules) {
            // A bob DLL's code runs against bobrt.dll, not the compiler's runtime.
            if (module->libraryPath.empty() || !module->dll.empty() || target_ != hostSystem) {
                continue;
            }
            if (llvm::StringRef(module->libraryPath).ends_with(libraryExtension(hostSystem))) {
                auto generator = llvm::orc::StaticLibraryDefinitionGenerator::Load((*jit)->getObjLinkingLayer(), module->libraryPath.c_str());
                if (!generator) {
                    return fail(item, llvm::toString(generator.takeError()));
                }
                (*jit)->getMainJITDylib().addGenerator(std::move(*generator));
            }
            else if (auto buffer = llvm::MemoryBuffer::getFile(module->libraryPath)) {
                if (llvm::Error error = (*jit)->addObjectFile(std::move(*buffer))) {
                    return fail(item, llvm::toString(std::move(error)));
                }
            }
        }
        // Last, after the runtime and the modules: C imports only the final link supplies.
        std::set<std::string> imports;
        for (const auto& message : model_.messages) {
            if (message->externImport) {
                imports.insert(message->cSymbol);
            }
        }
        std::vector<std::string> prefixes;
        for (const auto& module : model_.modules) {
            if (!module->dll.empty() || module->libraryPath.empty() || target_ != hostSystem) {
                prefixes.push_back("bob." + module->name + ".");
                prefixes.push_back("class." + module->name + ".");
            }
        }

        const std::string thunk = "bob.compiletime.thunk";
        auto context = std::make_unique<llvm::LLVMContext>();
        std::unique_ptr<llvm::Module> module =
            codegen::generateEvaluationModule(unit_, model_, *context, (*jit)->getDataLayout().getStringRepresentation(),
                                              (*jit)->getTargetTriple().str(), item, thunk);
        std::set<std::string> otherTargetData;
        if (target_ != hostSystem || skipsModules_) {
            for (const llvm::GlobalVariable& global : module->globals()) {
                if (global.isDeclaration()) {
                    otherTargetData.insert(global.getName().str());
                }
            }
        }
        uint64_t largestObject = 0;
        for (const auto& info : model_.classes) {
            if (!info->isProtocol) {
                largestObject = std::max(largestObject, sema::objectSize(info.get()));
            }
        }
        (*jit)->getMainJITDylib().addGenerator(
            std::make_unique<LinkedLaterGenerator>(**jit, std::move(imports), std::move(prefixes), std::move(otherTargetData), largestObject));
        if (hostSystem == TargetSystem::macos) {
            codegen::dropComdats(*module);
            codegen::splitSmallArguments(*module);
        }
        codegen::probeStacks(*module, hostSystem);
        std::string problems;
        llvm::raw_string_ostream stream(problems);
        if (verifyIr_ && llvm::verifyModule(*module, &stream)) {
            return fail(item, "internal error, invalid code was generated:\n" + problems);
        }
        if (llvm::Error error = (*jit)->addIRModule(llvm::orc::ThreadSafeModule(std::move(module), std::move(context)))) {
            return fail(item, llvm::toString(std::move(error)));
        }
        auto address = (*jit)->lookup(thunk);
        if (!address) {
            return fail(item, llvm::toString(address.takeError()));
        }
        auto entry = address->toPtr<void (*)(void*)>();

        uint64_t size = item->type != nullptr && item->type->kind != TypeKind::voidType ? sema::sizeOf(item->type) : 8;
        std::vector<uint64_t> out((size + 7) / 8 + 1, 0);
        hosted::RunResult result = hosted::run(entry, out.data(), timeoutMilliseconds);

        bool reportedError = false;
        for (const hosted::Diagnostic& diagnostic : result.diagnostics) {
            auto node = static_cast<const ast::Node*>(diagnostic.node);
            SourceRange range = node != nullptr ? node->range : item->node->range;
            if (diagnostic.kind == 0) {
                diagnostics_.error(range, "compiletime.error", diagnostic.text);
                reportedError = true;
            }
            else {
                diagnostics_.report(diagnostic.kind == 1 ? Severity::warning : Severity::note, range,
                                    diagnostic.kind == 1 ? "compiletime.warning" : "compiletime.note", diagnostic.text);
            }
        }
        if (result.stillRunning) {
            // Its code and memory have to stay until bobc ends, and nothing else can run.
            static_cast<void>(jit->release());
            static_cast<void>(new std::vector<uint64_t>(std::move(out)));
            stopped_ = true;
        }
        if (result.timedOut) {
            return fail(item, "it ran for more than " + std::to_string(timeoutMilliseconds / 1000) + " seconds (an endless loop?)");
        }
        if (skipsModules_ && !result.completed && ownerOf(result.unavailable) != nullptr) {
            skipped_.insert(item);
            return true;
        }
        if (const sema::ModuleInfo* owner = target_ != hostSystem && !result.completed ? ownerOf(result.unavailable) : nullptr) {
            diagnostics_.error(item->node->range, "compiletime.otherTarget",
                               "couldn't run " + describe(item) + ": it needs code from module '" + owner->name + "', which is compiled for " +
                                   targetName(target_) + ", and compile-time code runs on " + targetName(hostSystem) + ", where bobc does");
            return false;
        }
        if (!result.completed) {
            std::string detail = result.output.empty() ? "" : " (" + result.output.substr(0, result.output.find('\n')) + ")";
            return fail(item, std::string("it trapped: ") + trapText(result.trapReason) + detail);
        }
        if (reportedError) {
            return false;
        }
        if (item->kind != CompileTimeItem::Kind::block) {
            model_.constValues.push_back(std::make_unique<ConstValue>(readValue(reinterpret_cast<const uint8_t*>(out.data()), item->type)));
            item->value = model_.constValues.back().get();
        }
        return true;
    }

    const ast::Unit* unit_;
    sema::SemanticModel& model_;
    DiagnosticEngine& diagnostics_;
    const TargetSystem target_;
    const bool verifyIr_;
    const bool skipsModules_;
    std::set<const CompileTimeItem*> skipped_;
    // An item ran out of time and can't be ended (hosted::RunResult::stillRunning).
    bool stopped_ = false;
    std::map<const CompileTimeItem*, int> state_;
};

}

bool needsMissingLibrary(const sema::SemanticModel& model, TargetSystem target)
{
    // Another system's code never runs here, so its library isn't waited for.
    return target == hostSystem &&
           std::any_of(model.modules.begin(), model.modules.end(),
                       [&](const auto& module) { return module->dll.empty() && module->libraryPath.empty() && model.modulesRun.count(module->name) != 0; });
}

bool evaluate(const ast::Unit* unit, sema::SemanticModel& model, DiagnosticEngine& diagnostics, TargetSystem target, bool verifyIr)
{
    if (model.compileTimeItems.empty()) {
        return true;
    }
    Evaluator evaluator(unit, model, diagnostics, target, verifyIr);
    const bool ok = evaluator.run();
    sema::reportCopiesAtUses(model, diagnostics);
    return ok;
}

std::optional<size_t> evaluateWithoutModules(const ast::Unit* unit, sema::SemanticModel& model, DiagnosticEngine& diagnostics, TargetSystem target, bool verifyIr)
{
    Evaluator evaluator(unit, model, diagnostics, target, verifyIr, true);
    const bool ok = evaluator.run();
    sema::reportCopiesAtUses(model, diagnostics);
    return ok ? std::optional(evaluator.skippedCount()) : std::nullopt;
}

}
