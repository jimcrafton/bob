#include "codegenInternal.h"
#include "analyzer.h"
#include "layout.h"

#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <algorithm>
#include <cmath>

namespace bob::codegen::detail {

// ---------------------------------------------------------------------------
// module structure

std::unique_ptr<llvm::Module> Generator::run(const Unit* unit)
{
    module_ = std::make_unique<llvm::Module>(unit->name.empty() ? "bob" : unit->name, context_);
    module_->setDataLayout(dataLayout_);
    if (!triple_.empty()) {
        module_->setTargetTriple(llvm::Triple(triple_));
    }
    if (shared_.debugSource != nullptr) {
        debug_ = std::make_unique<DebugInfo>(*module_, model_, *shared_.debugSource, shared_.optimized, shared_.target);
        debugsModule_ = unit->unitKind == ast::UnitKind::module || unit->unitKind == ast::UnitKind::library;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* voidType = builder_.getVoidTy();
    auto runtime = [&](const char* name, llvm::Type* result, std::vector<llvm::Type*> params) {
        return llvm::Function::Create(llvm::FunctionType::get(result, params, false), llvm::GlobalValue::ExternalLinkage, name,
                                      module_.get());
    };
    trapFunction_ = runtime(abi::trapSymbol, voidType, {builder_.getInt32Ty()});
    trapFunction_->setDoesNotReturn();
    trapFunction_->setDoesNotThrow();
    retainFunction_ = runtime("bobRetain", voidType, {ptr});
    releaseFunction_ = runtime("bobRelease", voidType, {ptr});
    allocFunction_ = runtime("bobAllocObject", ptr, {ptr});
    msgSendFunction_ = runtime("bob_msgSend", voidType, {});
    if (evaluating_ == nullptr && (unit->unitKind == ast::UnitKind::module || unit->unitKind == ast::UnitKind::library)) {
        std::string fingerprint;
        sema::writeInterface(unit, model_, fingerprint);
        identitySuffix_ = "#" + fingerprint;
    }

    for (const auto& [id, object] : model_.stackObjects) {
        stackObjectsOf_[object.block != nullptr ? static_cast<const void*>(object.block) : object.message].push_back({id, &object});
    }
    for (const auto& info : model_.classes) {
        declareClass(info.get());
    }
    for (const auto& message : model_.messages) {
        bool isInitializer = message->owner != nullptr && message.get() == message->owner->initializer;
        // @[compiletime] messages only run inside evaluation modules (and the
        // synthesized contexts of compile-time items only as their thunk).
        bool exported = message->origin.exported || (message->owner != nullptr && message->owner->origin.exported);
        bool skip = isCompileTimeContext(message.get()) || (message->compileTimeOnly && evaluating_ == nullptr && !exported);
        if (!isInitializer && !message->isRequired && !skip) {
            declareMessage(message.get());
        }
    }
    for (const auto& message : model_.messages) {
        bool imported = message->imported || (message->owner != nullptr && message->owner->origin.module != nullptr);
        if (functions_.count(message.get()) != 0 && (!imported || message->externImport)) {
            emitMessage(message.get());
        }
    }
    emitExportedContracts();
    if (evaluating_ == nullptr) {
        for (const auto& executor : model_.executors) {
            if (executor->origin.module == nullptr) {
                executorAddress(executor.get());   // importers may use it when this unit doesn't
            }
        }
    }
    for (const auto& info : model_.classes) {
        emitClass(info.get());
    }
    if (evaluating_ == nullptr && shared_.exportUnit) {
        emitDllDispatch();
    }
    if (evaluating_ != nullptr) {
        emitThunk();
    }
    else if (model_.freestanding && unit->unitKind == ast::UnitKind::program) {
        emitPlatformHooks();
    }
    else if (model_.program.main != nullptr) {
        emitEntryPoint();
    }
    if (evaluating_ == nullptr && shared_.sharedEntry != GenerateOptions::SharedEntry::none) {
        emitSharedEntry();
    }
    emitCoreMessages();
    for (llvm::BasicBlock* trap : trapBlocks_) {
        trap->moveAfter(&trap->getParent()->back());
    }
    // A C function that's never called isn't referred to, so it needn't exist on this target.
    for (const auto& message : model_.messages) {
        const auto wrapper = message->externImport ? functions_.find(message.get()) : functions_.end();
        if (wrapper != functions_.end() && wrapper->second->use_empty()) {
            wrapper->second->eraseFromParent();
            functions_.erase(wrapper);
        }
    }
    if (shared_.optimized) {
        checkArraysOnce(*module_);
    }
    lowerLargeAggregates(*module_);
    capMemoryAlignment(*module_);
    applyDllStorage(unit);
    if (debug_ != nullptr) {
        describeClasses();
        debug_->finish();
        if (!debug_->isDwarf()) {
            natvis_.emit(*module_);
        }
    }
    return std::move(module_);
}

// An image that shares bobrt.dll (design §6.9) brackets its own class registry section
// and registers it at start: a program in bobStart, before running main; a bob DLL in its
// DLL entry, when it's loaded (at program start, or by `Library load:`).
void Generator::emitSharedEntry()
{
    if (shared_.target == TargetSystem::macos) {
        emitMacosImageStart();
        return;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::ArrayType* slot = llvm::ArrayType::get(ptr, 1);
    llvm::ArrayType* linkSlot = llvm::ArrayType::get(ptr, sizeof(BobClassLink) / 8);
    auto bracket = [&](const char* name, const char* section, llvm::ArrayType* type) {
        auto global = new llvm::GlobalVariable(*module_, type, true, llvm::GlobalValue::InternalLinkage, llvm::Constant::getNullValue(type), name);
        global->setSection(section);
        global->setAlignment(llvm::Align(8));
        llvm::appendToUsed(*module_, {global});
        return global;
    };
    llvm::GlobalVariable* start = bracket("bob.registry.start", ".bobcls$a", slot);
    llvm::GlobalVariable* end = bracket("bob.registry.end", ".bobcls$z", slot);
    llvm::GlobalVariable* linkStart = bracket("bob.links.start", ".bobsup$a", linkSlot);
    llvm::GlobalVariable* linkEnd = bracket("bob.links.end", ".bobsup$z", linkSlot);
    llvm::Constant* first = llvm::ConstantExpr::getInBoundsGetElementPtr(ptr, start, builder_.getInt64(1));
    llvm::Constant* firstLink = llvm::ConstantExpr::getInBoundsGetElementPtr(linkSlot, linkStart, builder_.getInt64(1));
    llvm::FunctionCallee linkClasses = module_->getOrInsertFunction("bobLinkClasses", llvm::FunctionType::get(builder_.getVoidTy(), {ptr, ptr}, false));
    llvm::FunctionCallee registerClasses =
        module_->getOrInsertFunction("bobRegisterClasses", llvm::FunctionType::get(builder_.getVoidTy(), {ptr, ptr, ptr}, false));
    llvm::IRBuilderBase::InsertPoint saved = builder_.saveIP();
    if (shared_.sharedEntry == GenerateOptions::SharedEntry::program) {
        llvm::Function* entry = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {}, false), llvm::GlobalValue::ExternalLinkage,
                                                       abi::entrySymbol, module_.get());
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", entry));
        llvm::Constant* imageBase = module_->getOrInsertGlobal("__ImageBase", builder_.getInt8Ty());
        builder_.CreateCall(linkClasses, {firstLink, linkEnd});
        builder_.CreateCall(registerClasses, {first, end, imageBase});
        llvm::FunctionCallee runProgram =
            module_->getOrInsertFunction("bobRunProgram", llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false));
        builder_.CreateCall(runProgram, {module_->getFunction(abi::mainSymbol)});
        builder_.CreateUnreachable();
    }
    else {
        llvm::Function* entry = llvm::Function::Create(llvm::FunctionType::get(i32, {ptr, i32, ptr}, false), llvm::GlobalValue::ExternalLinkage,
                                                       abi::sharedDllEntrySymbol, module_.get());
        llvm::BasicBlock* body = llvm::BasicBlock::Create(context_, "entry", entry);
        llvm::BasicBlock* attach = llvm::BasicBlock::Create(context_, "attach", entry);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "done", entry);
        builder_.SetInsertPoint(body);
        // DLL_PROCESS_ATTACH
        builder_.CreateCondBr(builder_.CreateICmpEQ(entry->getArg(1), builder_.getInt32(1)), attach, done);
        builder_.SetInsertPoint(attach);
        builder_.CreateCall(linkClasses, {firstLink, linkEnd});
        builder_.CreateCall(registerClasses, {first, end, entry->getArg(0)});
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
        builder_.CreateRet(builder_.getInt32(1));
    }
    builder_.restoreIP(saved);
}

// On macOS the linker brackets the sections, and `libbobrt.dylib` does the rest (platform/macos/macosImages.cpp): called
// from a program's `main`, or a library's constructor, for which its exported symbol abi::libraryImageSymbol stands.
void Generator::emitMacosImageStart()
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i32 = builder_.getInt32Ty();
    llvm::Type* none = builder_.getVoidTy();
    auto bracket = [&](const char* side, const char* section) {
        // Without LLVM's underscore in front.
        const std::string name = "\1section$" + std::string(side) + "$" + llvm::StringRef(section).split(',').first.str() + "$" + llvm::StringRef(section).split(',').second.str();
        return module_->getOrInsertGlobal(name, ptr);
    };
    std::vector<llvm::Value*> image = {bracket("start", abi::machOClassLinkSection), bracket("end", abi::machOClassLinkSection),
                                       bracket("start", abi::machOClassRegistrySection), bracket("end", abi::machOClassRegistrySection)};
    llvm::FunctionCallee startImage = module_->getOrInsertFunction("bobStartImage", llvm::FunctionType::get(none, {ptr, ptr, ptr, ptr, ptr}, false));
    llvm::IRBuilderBase::InsertPointGuard saved(builder_);
    if (shared_.sharedEntry == GenerateOptions::SharedEntry::program) {
        llvm::Function* entry = llvm::Function::Create(llvm::FunctionType::get(i32, {i32, ptr}, false), llvm::GlobalValue::ExternalLinkage, "main", module_.get());
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", entry));
        image.push_back(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
        builder_.CreateCall(startImage, image);
        llvm::FunctionCallee runProgram = module_->getOrInsertFunction("bobRunProgram", llvm::FunctionType::get(none, {ptr, i32, ptr}, false));
        builder_.CreateCall(runProgram, {module_->getFunction(abi::mainSymbol), entry->getArg(0), entry->getArg(1)});
        builder_.CreateUnreachable();
        return;
    }
    auto token = new llvm::GlobalVariable(*module_, builder_.getInt8Ty(), true, llvm::GlobalValue::ExternalLinkage, builder_.getInt8(0), abi::libraryImageSymbol);
    llvm::Function* start = llvm::Function::Create(llvm::FunctionType::get(none, {}, false), llvm::GlobalValue::InternalLinkage, "bob.library.start", module_.get());
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", start));
    image.push_back(token);
    builder_.CreateCall(startImage, image);
    builder_.CreateRetVoid();
    llvm::appendToGlobalCtors(*module_, start, 65535);
}

// Symbols cross a DLL boundary by name (`bob.<unit>.…`, `class.<unit>.…`): a bob DLL
// exports its own, and an image reaches another DLL's data through the import table.
// Calls need nothing: the import library's thunks stand in for the functions. On macOS dyld fills in every address, so
// importers need nothing at all, and a library hides what it doesn't export.
void Generator::applyDllStorage(const Unit* unit)
{
    auto ownedBy = [](llvm::StringRef name, const std::string& owner) {
        return name.starts_with("bob." + owner + ".") || name.starts_with("class." + owner + ".");
    };
    if (shared_.target == TargetSystem::macos) {
        if (shared_.exportUnit) {
            const std::vector<std::string> cSymbols = sema::cExports(model_);
            const std::set<llvm::StringRef> others(cSymbols.begin(), cSymbols.end());
            for (llvm::GlobalValue& global : module_->global_values()) {
                const bool isExported = global.hasExternalLinkage() &&
                                        (ownedBy(global.getName(), unit->name) || others.count(global.getName()) != 0 || global.getName() == abi::libraryImageSymbol);
                if (!global.isDeclaration() && !global.hasLocalLinkage() && !isExported) {
                    global.setVisibility(llvm::GlobalValue::HiddenVisibility);
                }
            }
        }
        return;
    }
    for (llvm::GlobalValue& global : module_->global_values()) {
        llvm::StringRef name = global.getName();
        if (global.isDeclaration()) {
            if (!llvm::isa<llvm::GlobalVariable>(global)) {
                continue;
            }
            for (const std::string& owner : shared_.dllUnits) {
                if (ownedBy(name, owner)) {
                    global.setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
                }
            }
        }
        else if (shared_.exportUnit && global.hasExternalLinkage() && ownedBy(name, unit->name)) {
            global.setDLLStorageClass(llvm::GlobalValue::DLLExportStorageClass);
        }
    }
}

// ---------------------------------------------------------------------------
// classes and objects

// Object layout: { class*, refCount, flags, fields... } with inherited fields first.
llvm::StructType* Generator::objectType(const sema::ClassInfo* info)
{
    auto it = objectTypes_.find(info);
    if (it != objectTypes_.end()) {
        return it->second;
    }
    llvm::StructType* type = llvm::StructType::create(context_, "object." + info->name);
    objectTypes_[info] = type;
    std::vector<llvm::Type*> fields{builder_.getPtrTy(), builder_.getInt32Ty(), builder_.getInt32Ty()};
    if (info->isShareable) {
        fields.push_back(llvm::ArrayType::get(builder_.getInt64Ty(), abi::shareableTurnSize / 8));
    }
    for (const sema::FieldInfo& field : info->fields) {
        fields.push_back(fieldStorageType(field));
    }
    type->setBody(fields);
    return type;
}

// Matches BobClass in src/shared/objectModel.h, followed by the vtable.
llvm::StructType* Generator::classInfoType(size_t vtableSize)
{
    llvm::Type* ptr = builder_.getPtrTy();
    return llvm::StructType::get(context_, {ptr, ptr, builder_.getInt64Ty(), ptr, ptr, builder_.getInt32Ty(), builder_.getInt32Ty(), ptr, ptr, ptr,
                                            ptr, ptr, llvm::ArrayType::get(ptr, vtableSize)});
}

llvm::Constant* Generator::classIdentity(const sema::ClassInfo* info)
{
    std::string suffix = identitySuffix_;
    if (info->isShared) {
        // The same whichever unit compiled it: the interfaces its code and what fills it in come from.
        suffix = info->origin.copy->home != nullptr ? "#" + info->origin.copy->home->fingerprint : identitySuffix_;
        for (const std::string& module : sema::modulesIn(info->type, model_)) {
            const sema::ModuleInfo* imported = model_.moduleNamed(module);
            suffix += imported != nullptr ? "#" + imported->fingerprint : identitySuffix_;
        }
    }
    if (suffix.empty()) {
        return llvm::ConstantPointerNull::get(builder_.getPtrTy());
    }
    llvm::Constant* text = llvm::ConstantDataArray::getString(context_, info->unitName + "." + info->name + suffix);
    return new llvm::GlobalVariable(*module_, text->getType(), true, llvm::GlobalValue::PrivateLinkage, text,
                                    "identity." + info->unitName + "." + info->name);
}

// A protocol's descriptor (BobProtocol): one link-once copy program-wide, so
// its address identifies the protocol across modules, as selectors do.
llvm::GlobalVariable* Generator::protocolGlobal(const sema::ClassInfo* protocol)
{
    auto it = protocolGlobals_.find(protocol);
    if (it != protocolGlobals_.end()) {
        return it->second;
    }
    std::string name = "bob.protocol." + protocol->unitName + "." + protocol->name;
    llvm::Constant* text = llvm::ConstantDataArray::getString(context_, protocol->name);
    auto nameGlobal = new llvm::GlobalVariable(*module_, text->getType(), true, llvm::GlobalValue::LinkOnceODRLinkage, text, name + ".name");
    nameGlobal->setComdat(module_->getOrInsertComdat(name + ".name"));
    llvm::Constant* qualifiedText = llvm::ConstantDataArray::getString(context_, protocol->unitName + "." + protocol->name);
    auto qualifiedGlobal =
        new llvm::GlobalVariable(*module_, qualifiedText->getType(), true, llvm::GlobalValue::LinkOnceODRLinkage, qualifiedText, name + ".qualified");
    qualifiedGlobal->setComdat(module_->getOrInsertComdat(name + ".qualified"));
    llvm::StructType* type = llvm::StructType::get(context_, {builder_.getPtrTy(), builder_.getInt64Ty(), builder_.getPtrTy()});
    llvm::Constant* value =
        llvm::ConstantStruct::get(type, {nameGlobal, builder_.getInt64(protocol->witnessSelectors().size()), qualifiedGlobal});
    auto global = new llvm::GlobalVariable(*module_, type, true, llvm::GlobalValue::LinkOnceODRLinkage, value, name);
    global->setComdat(module_->getOrInsertComdat(name));
    protocolGlobals_[protocol] = global;
    return global;
}

// `bob.witness(class, protocol)`, inlined at each protocol send. A class that
// receives a protocol send conforms to at least one protocol, so its first
// conformance entry can always be read: that's checked inline, with loads of
// memory that never changes, so a loop over one receiver looks its slot up
// once. Otherwise the runtime's bobWitness scans the list (its result depends
// only on its arguments, so it can be hoisted too) and traps if nothing matches.
llvm::Function* Generator::witnessFunction()
{
    if (llvm::Function* existing = module_->getFunction("bob.witness")) {
        return existing;
    }
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::FunctionType* type = llvm::FunctionType::get(ptr, {ptr, ptr}, false);
    llvm::Function* scan = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, "bobWitness", module_.get());
    scan->setDoesNotAccessMemory();
    scan->setDoesNotThrow();
    scan->setWillReturn();
    llvm::Function* function = llvm::Function::Create(type, llvm::GlobalValue::LinkOnceODRLinkage, "bob.witness", module_.get());
    function->setComdat(module_->getOrInsertComdat("bob.witness"));
    function->addFnAttr(llvm::Attribute::AlwaysInline);
    function->setDoesNotThrow();

    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    llvm::BasicBlock* entry = llvm::BasicBlock::Create(context_, "entry", function);
    llvm::BasicBlock* first = llvm::BasicBlock::Create(context_, "first", function);
    llvm::BasicBlock* other = llvm::BasicBlock::Create(context_, "scan", function);
    llvm::MDNode* invariant = llvm::MDNode::get(context_, {});
    auto invariantLoad = [&](llvm::Type* loaded, llvm::Value* address) {
        llvm::LoadInst* load = builder_.CreateLoad(loaded, address);
        load->setMetadata(llvm::LLVMContext::MD_invariant_load, invariant);
        return load;
    };
    llvm::Value* cls = function->getArg(0);
    llvm::Value* protocol = function->getArg(1);

    builder_.SetInsertPoint(entry);
    llvm::Value* list = invariantLoad(ptr, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), cls, 56));
    llvm::Value* candidate = invariantLoad(ptr, list);
    llvm::Value* witness = invariantLoad(ptr, builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), list, 8));
    builder_.CreateCondBr(builder_.CreateICmpEQ(candidate, protocol), first, other);

    builder_.SetInsertPoint(first);
    builder_.CreateRet(witness);

    builder_.SetInsertPoint(other);
    builder_.CreateRet(builder_.CreateCall(scan, {cls, protocol}));
    builder_.restoreIP(savedPoint);
    return function;
}

// The class's conformance list: a witness table for each protocol it conforms
// to, in that protocol's slot order. Returns {list, count}.
std::pair<llvm::Constant*, uint32_t> Generator::emitConformances(const sema::ClassInfo* info)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::StructType* entryType = llvm::StructType::get(context_, {ptr, ptr});
    std::vector<llvm::Constant*> entries;
    for (const sema::ClassInfo* protocol : info->conformedProtocols()) {
        dependOnLayout(protocol, true);
        std::vector<llvm::Constant*> slots;
        for (const std::string& selector : protocol->witnessSelectors()) {
            const sema::MessageInfo* implementation = info->lookup(selector);
            auto function = implementation != nullptr ? functions_.find(implementation) : functions_.end();
            if (function == functions_.end()) {
                slots.push_back(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
            }
            else if (info->isShareable || info->executor != nullptr) {
                slots.push_back(turnTakingThunk(implementation, info));
            }
            else {
                slots.push_back(changesInDll(info, implementation) ? inheritedThunk(implementation, info) : function->second);
            }
        }
        llvm::ArrayType* tableType = llvm::ArrayType::get(ptr, slots.size());
        auto table = new llvm::GlobalVariable(*module_, tableType, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(tableType, slots),
                                              "witness." + info->unitName + "." + info->name + "." + protocol->name);
        entries.push_back(llvm::ConstantStruct::get(entryType, {protocolGlobal(protocol), table}));
    }
    if (entries.empty()) {
        return {llvm::ConstantPointerNull::get(builder_.getPtrTy()), 0};
    }
    llvm::ArrayType* listType = llvm::ArrayType::get(entryType, entries.size());
    auto list = new llvm::GlobalVariable(*module_, listType, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(listType, entries),
                                         "conformances." + info->unitName + "." + info->name);
    return {list, static_cast<uint32_t>(entries.size())};
}

// Selectors are unique strings; bob_msgSend compares them by address.
llvm::GlobalVariable* Generator::selectorGlobal(const std::string& selector)
{
    auto it = selectors_.find(selector);
    if (it != selectors_.end()) {
        return it->second;
    }
    llvm::Constant* text = llvm::ConstantDataArray::getString(context_, selector);
    // One copy program-wide: modules each emit it, and the linker keeps one (COMDAT),
    // so selectors compare by address across module boundaries.
    std::string name = "bob.sel." + selector;
    auto global = new llvm::GlobalVariable(*module_, text->getType(), true, llvm::GlobalValue::LinkOnceODRLinkage, text, name);
    global->setComdat(module_->getOrInsertComdat(name));
    selectors_[selector] = global;
    return global;
}

// bob_msgSend (reflection) calls an implementation as (self, selector, args...),
// keeping the selector in its register; compiled messages take (self, args...).
// This adapter drops the selector. Only the method table refers to it.
llvm::Function* Generator::reflectionThunk(const sema::MessageInfo* message)
{
    auto it = reflectionThunks_.find(message);
    if (it != reflectionThunks_.end()) {
        return it->second;
    }
    llvm::Function* target = functions_.at(message);
    if (message->owner != nullptr && (message->owner->isShareable || message->owner->executor != nullptr)) {
        target = turnTakingThunk(message, message->owner);
    }
    llvm::FunctionType* targetType = target->getFunctionType();
    // A failing message's hidden failure slot is the thunk's own: reflection has no caller to hand a failure to.
    bool fails = message->slotFailureType != nullptr;
    std::vector<llvm::Type*> params{builder_.getPtrTy(), builder_.getPtrTy()};
    params.insert(params.end(), targetType->param_begin() + 1, targetType->param_end() - (fails ? 1 : 0));
    llvm::Function* thunk = llvm::Function::Create(llvm::FunctionType::get(targetType->getReturnType(), params, false),
                                                   llvm::GlobalValue::InternalLinkage, message->symbolName + ".msgSend", module_.get());
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", thunk));
    std::vector<llvm::Value*> args{thunk->getArg(0)};
    for (unsigned i = 2; i < thunk->arg_size(); ++i) {
        args.push_back(thunk->getArg(i));
    }
    llvm::StructType* slotType = fails ? failureSlotType(message->slotFailureType) : nullptr;
    llvm::Value* slot = nullptr;
    if (fails) {
        slot = builder_.CreateAlloca(slotType, nullptr, "failure");
        builder_.CreateStore(builder_.getFalse(), builder_.CreateStructGEP(slotType, slot, 0));
        args.push_back(slot);
    }
    llvm::CallInst* call = builder_.CreateCall(target, args);
    if (fails) {
        llvm::Function* savedFunction = function_;
        function_ = thunk;
        trapIf(builder_.CreateLoad(builder_.getInt1Ty(), builder_.CreateStructGEP(slotType, slot, 0)), abi::TrapReason::unhandledFailure);
        function_ = savedFunction;
    }
    else {
        call->setTailCall();
    }
    if (targetType->getReturnType()->isVoidTy()) {
        builder_.CreateRetVoid();
    }
    else {
        builder_.CreateRet(call);
    }
    builder_.restoreIP(savedPoint);
    reflectionThunks_[message] = thunk;
    return thunk;
}

// Messages take (self, params...); a class-side one's self is the class it's sent to. C functions,
// interrupt handlers and a unit's own messages have none.
llvm::FunctionType* Generator::methodType(const sema::MessageInfo* message)
{
    std::vector<llvm::Type*> params;
    if (message->self != nullptr) {
        // An extension message on a value type takes self by value, unless it changes it.
        params.push_back(message->extension != nullptr && !message->isMutating ? llvmType(message->self->type) : builder_.getPtrTy());
    }
    for (const sema::LocalInfo* param : message->params) {
        params.push_back(llvmType(param->type));
    }
    if (message->slotFailureType != nullptr) {
        params.push_back(builder_.getPtrTy());
    }
    return llvm::FunctionType::get(llvmType(message->returnType), params, false);
}

void Generator::declareClass(const sema::ClassInfo* info)
{
    if (info->isProtocol) {
        return;
    }
    objectType(info);
    llvm::Type* ptr = builder_.getPtrTy();
    // An exported class is defined here for importers; an imported one is defined
    // by its module (design §11.5). Symbols carry the declaring unit's name.
    bool imported = info->origin.module != nullptr;
    auto linkage = info->isShared                          ? llvm::GlobalValue::LinkOnceODRLinkage
                   : imported || info->origin.exported ? llvm::GlobalValue::ExternalLinkage
                                                       : llvm::GlobalValue::InternalLinkage;
    std::string prefix = info->unitName + "." + info->name;
    classGlobals_[info] = new llvm::GlobalVariable(*module_, classInfoType(info->vtable.size()), false, linkage, nullptr, "class." + prefix);
    destroyFunctions_[info] = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false), linkage,
                                                     "bob." + prefix + ".destroy", module_.get());
    initFunctions_[info] = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {ptr, builder_.getInt64Ty()}, false), linkage,
                                                  "bob." + prefix + ".fields", module_.get());
    initsFunctions_[info] = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {ptr}, false), linkage,
                                                   "bob." + prefix + ".inits", module_.get());
    newFunctions_[info] = llvm::Function::Create(llvm::FunctionType::get(ptr, {}, false), linkage, "bob." + prefix + ".new", module_.get());
    for (llvm::GlobalObject* each : std::initializer_list<llvm::GlobalObject*>{classGlobals_[info], destroyFunctions_[info], initFunctions_[info], initsFunctions_[info],
                                                                              newFunctions_[info]}) {
        mergeCopies(each);
    }
}

// Every unit that uses a shared generic class compiles it; the linker keeps one of each symbol (COFF needs a COMDAT for that).
void Generator::mergeCopies(llvm::GlobalObject* global)
{
    if (global->hasLinkOnceODRLinkage()) {
        global->setComdat(module_->getOrInsertComdat(global->getName()));
    }
}

llvm::Value* Generator::fieldAddress(llvm::Value* object, const sema::FieldInfo* field)
{
    dependOnLayout(field->owner, false);
    unsigned first = field->owner->isShareable ? 4 : 3;
    llvm::Value* address = builder_.CreateStructGEP(objectType(field->owner), object, field->index + first, field->name);
    // A @[mutex] field's value follows its lock.
    if (field->isMutex || field->isSpinLock) {
        return builder_.CreateStructGEP(fieldStorageType(*field), address, 1, field->name + ".value");
    }
    return address;
}

llvm::Value* Generator::selfValue()
{
    return builder_.CreateLoad(builder_.getPtrTy(), addressOf(message_->self), "self");
}

void Generator::emitClass(const sema::ClassInfo* info)
{
    if (info->isProtocol || info->origin.module != nullptr) {
        return;
    }
    llvm::Type* ptr = builder_.getPtrTy();

    // destroy: release the object's reference fields
    function_ = destroyFunctions_.at(info);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));
    // Each class's own `destroy`, subclass first, while every field is still set.
    for (const sema::ClassInfo* c = info; c != nullptr; c = c->superclass) {
        if (c->destroyMessage != nullptr) {
            builder_.CreateCall(functions_.at(c->destroyMessage), {function_->getArg(0)});
        }
    }
    if (info == model_.fileClass) {
        // The built-in File closes its handle when its last owner lets go (design §10.3).
        llvm::Value* handle = builder_.CreateLoad(builder_.getInt64Ty(), fieldAddress(function_->getArg(0), &info->fields[0]));
        builder_.CreateCall(runtimeFunction("bobFileClose", builder_.getVoidTy(), {builder_.getInt64Ty()}), {handle});
    }
    if (info == model_.nativeThreadClass) {
        llvm::Value* handle = builder_.CreateLoad(builder_.getInt64Ty(), fieldAddress(function_->getArg(0), &info->fields[0]));
        builder_.CreateCall(runtimeFunction("bobNativeHandleClose", builder_.getVoidTy(), {builder_.getInt64Ty()}), {handle});
    }
    for (const sema::FieldInfo& field : info->fields) {
        if (sema::needsCleanup(field.type)) {
            dropHeld(builder_.CreateLoad(llvmType(field.type), fieldAddress(function_->getArg(0), &field)), field.type, field.ownership);
        }
    }
    builder_.CreateRetVoid();

    // fields(object, passed): the field initializers, superclass first, skipping
    // the fields a constructor message passed (bit n of `passed` = field n).
    bool hasInitializers = std::any_of(info->fields.begin(), info->fields.end(),
                                       [&](const sema::FieldInfo& field) { return field.owner == info && field.initializer != nullptr; });
    if (hasInitializers && info->decl != nullptr) {
        describeFunction(initFunctions_.at(info), debugName(info->initializer), info->decl->nameRange);
    }
    beginFunction(initFunctions_.at(info), info->initializer, info->initializer->locals);
    if (info->decl != nullptr) {
        locateAt(info->decl->nameRange);
    }
    llvm::Value* object = function_->getArg(0);
    llvm::Value* passed = function_->getArg(1);
    if (info->superclass != nullptr) {
        builder_.CreateCall(initFunctions_.at(info->superclass), {object, passed});
    }
    for (const sema::FieldInfo& field : info->fields) {
        if (field.owner != info) {
            continue;
        }
        llvm::Constant* initial = defaultValue(field.type);
        // Objects start zero-filled, so a field defaulting to zero needs no code.
        if (field.initializer == nullptr && !field.constructsDefault && initial->isNullValue()) {
            continue;
        }
        llvm::BasicBlock* set = llvm::BasicBlock::Create(context_, "field." + field.name, function_);
        llvm::BasicBlock* next = llvm::BasicBlock::Create(context_, "field.next", function_);
        llvm::Value* bit = builder_.CreateAnd(passed, builder_.getInt64(uint64_t(1) << field.index));
        builder_.CreateCondBr(builder_.CreateICmpEQ(bit, builder_.getInt64(0)), set, next);
        builder_.SetInsertPoint(set);
        size_t mark = temporaries_.size();
        llvm::Value* value = initial;
        KeepLocation keep(builder_);
        locate(field.initializer);
        if (field.initializer != nullptr) {
            value = emitOwnedAs(field.initializer, field.type);
        }
        else if (field.constructsDefault) {
            const sema::ClassInfo* held = field.type->classInfo;
            llvm::Function* create = newFunctions_.at(held);
            // Reflection, or a class value, may be making `info` anywhere.
            if (held->executor != nullptr && held->executor != info->executor) {
                create = executorThunk(create, held->executor, held->name);
            }
            value = builder_.CreateCall(create, {}, field.name);
        }
        initializeHeld(fieldAddress(object, &field), value, field.type, field.ownership);
        flushTemporaries(mark);
        builder_.CreateBr(next);
        builder_.SetInsertPoint(next);
    }
    emitReturn(nullptr);

    // inits(object): each class's own `init`, superclass first. When it returns the object is complete.
    function_ = initsFunctions_.at(info);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));
    if (info->superclass != nullptr) {
        builder_.CreateCall(initsFunctions_.at(info->superclass), {function_->getArg(0)});
    }
    if (info->initMessage != nullptr) {
        builder_.CreateCall(functions_.at(info->initMessage), {function_->getArg(0)});
    }
    builder_.CreateRetVoid();

    // new: the default constructor behind `x: C;` and default-constructed fields.
    function_ = newFunctions_.at(info);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));
    llvm::Value* created = builder_.CreateCall(allocFunction_, {classGlobals_.at(info)}, "object");
    builder_.CreateCall(initFunctions_.at(info), {created, builder_.getInt64(0)});
    builder_.CreateCall(initsFunctions_.at(info), {created});
    builder_.CreateRet(created);

    // class info: header, method table for reflection, vtable. What reflection
    // gets depends on the class's level (design §9): from `identity` the name and
    // the selectors (for respondsTo:), and only at `invoke` the implementations
    // bob_msgSend jumps to.
    std::vector<llvm::Constant*> entries;
    llvm::StructType* entryType = llvm::StructType::get(context_, {ptr, ptr});
    bool named = info->reflectLevel >= sema::ReflectLevel::identity;
    bool invocable = info->reflectLevel >= sema::ReflectLevel::invoke;
    for (const sema::MessageInfo* method : info->methodList) {
        if (named && functions_.count(method) != 0) {
            llvm::Constant* imp = invocable ? static_cast<llvm::Constant*>(reflectionThunk(method)) : llvm::ConstantPointerNull::get(builder_.getPtrTy());
            entries.push_back(llvm::ConstantStruct::get(entryType, {selectorGlobal(method->selector), imp}));
        }
    }
    llvm::ArrayType* tableType = llvm::ArrayType::get(entryType, entries.size());
    auto table = new llvm::GlobalVariable(*module_, tableType, true, llvm::GlobalValue::PrivateLinkage,
                                          llvm::ConstantArray::get(tableType, entries), "methods." + info->unitName + "." + info->name);
    std::vector<llvm::Constant*> vtable;
    const bool linksLater = inheritsFromDll(info);
    // An @[async] message's slot holds its `.start`: every send to it is queued.
    // Sent to an object seen as a superclass that runs anywhere, a message checks where it is.
    const sema::ClassInfo* anywhere = info->executor != nullptr ? info->superclass : nullptr;
    while (anywhere != nullptr && anywhere->executor != nullptr) {
        anywhere = anywhere->superclass;
    }
    for (const sema::MessageInfo* method : info->vtable) {
        auto function = method != nullptr && !changesInDll(info, method) ? functions_.find(method) : functions_.end();
        if (function == functions_.end()) {
            vtable.push_back(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
        }
        else if (anywhere != nullptr && method->executor != nullptr && !method->isAsync && anywhere->slotOf(method->selector) >= 0) {
            vtable.push_back(executorThunk(function->second, info->executor, info->name + " " + method->selector));
        }
        else {
            vtable.push_back(callee(method));
        }
    }
    llvm::StructType* type = classInfoType(info->vtable.size());
    llvm::Constant* name = named ? heapStringLiteral(info->name) : llvm::ConstantPointerNull::get(builder_.getPtrTy());
    uint64_t size = module_->getDataLayout().getTypeAllocSize(objectType(info));
    llvm::Constant* superclass = info->superclass != nullptr && !linksLater ? static_cast<llvm::Constant*>(classGlobals_.at(info->superclass))
                                                                            : llvm::ConstantPointerNull::get(builder_.getPtrTy());
    if (linksLater) {
        linkSuperclass(info);
    }
    auto [conformances, conformanceCount] = emitConformances(info);
    classGlobals_.at(info)->setInitializer(llvm::ConstantStruct::get(
        type, {superclass, name, builder_.getInt64(size), info->executor != nullptr ? destroyOnExecutor(info) : destroyFunctions_.at(info), table, builder_.getInt32(static_cast<uint32_t>(entries.size())),
               builder_.getInt32(conformanceCount), llvm::ConstantPointerNull::get(builder_.getPtrTy()), conformances, emitClassMeta(info),
               classIdentity(info), emitClassTable(info), llvm::ConstantArray::get(llvm::ArrayType::get(ptr, vtable.size()), vtable)}));
}

bool Generator::inOtherDll(const sema::ClassInfo* info) const
{
    return info != nullptr && info->origin.module != nullptr && shared_.dllUnits.count(info->origin.module->name) != 0;
}

bool Generator::inheritsFromDll(const sema::ClassInfo* info) const
{
    const sema::ClassInfo* above = info->superclass;
    while (above != nullptr && !inOtherDll(above)) {
        above = above->superclass;
    }
    return above != nullptr;
}

void Generator::linkSuperclass(const sema::ClassInfo* info)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Type* i32 = builder_.getInt32Ty();
    const std::string name = info->unitName + "." + info->name;
    uint32_t depth = 0;
    for (const sema::ClassInfo* above = info->superclass; above != nullptr; above = above->superclass) {
        dependOnLayout(above, false);
        dependOnLayout(above, true);
        ++depth;
    }
    llvm::GlobalVariable* superclass = classGlobals_.at(info->superclass);
    llvm::Constant* slot = inOtherDll(info->superclass) && shared_.target == TargetSystem::windows
                               ? module_->getOrInsertGlobal(("__imp_" + superclass->getName()).str(), ptr)
                               : new llvm::GlobalVariable(*module_, ptr, true, llvm::GlobalValue::PrivateLinkage, superclass, "superclass." + name);
    llvm::GlobalVariable* cls = classGlobals_.at(info);
    cls->setExternallyInitialized(true);
    llvm::StructType* type = llvm::StructType::get(context_, {ptr, ptr, i32, i32, i32, i32});
    llvm::Constant* value = llvm::ConstantStruct::get(
        type, {cls, slot, builder_.getInt32(static_cast<uint32_t>(info->superclass->vtable.size())),
               builder_.getInt32(static_cast<uint32_t>(info->superclass->classSlots.size())), builder_.getInt32(depth), builder_.getInt32(0)});
    auto link = new llvm::GlobalVariable(*module_, type, true, llvm::GlobalValue::PrivateLinkage, value, "link." + name);
    link->setSection(shared_.target == TargetSystem::macos ? abi::machOClassLinkSection : abi::classLinkSection);
    link->setAlignment(llvm::Align(8));
    llvm::appendToUsed(*module_, {link});
}

namespace {

std::string layoutSymbol(const sema::ClassInfo* info, bool ofMessages)
{
    return "bob." + info->unitName + "." + info->name + (ofMessages ? ".layout.messages." + sema::messageLayout(info) : ".layout.fields." + sema::fieldLayout(info));
}

std::string dispatchSymbol(const sema::ClassInfo* info, const sema::MessageInfo* message)
{
    return "bob." + info->unitName + "." + info->name + (message->isInstance ? ".send." : ".class.send.") + sema::selectorSymbol(message->selector);
}

bool isDispatched(const sema::MessageInfo* message)
{
    return message->self != nullptr && message->owner != nullptr && !message->externC && !message->isInterrupt && !message->isDeferred && !message->compileTimeOnly &&
           !message->isInit && !message->isDestroy;
}

}

// The image imports the symbol the class's DLL names after the layout, so with a DLL whose
// class is laid out otherwise it doesn't load.
void Generator::dependOnLayout(const sema::ClassInfo* info, bool ofMessages)
{
    if (!inOtherDll(info) || !layoutsUsed_.insert({info, ofMessages}).second) {
        return;
    }
    const std::string symbol = layoutSymbol(info, ofMessages);
    llvm::Constant* slot = shared_.target == TargetSystem::macos ? module_->getOrInsertGlobal(symbol, builder_.getInt8Ty())
                                                                 : module_->getOrInsertGlobal("__imp_" + symbol, builder_.getPtrTy());
    auto use = new llvm::GlobalVariable(*module_, builder_.getPtrTy(), true, llvm::GlobalValue::PrivateLinkage, slot, "uses." + symbol);
    llvm::appendToUsed(*module_, {use});
}

// What a bob DLL exports so that a later version can change what a send runs: a function for
// each message of each exported class, which looks the implementation up in the receiver's
// class. Importers send through these. And the symbols dependOnLayout uses.
void Generator::emitDllDispatch()
{
    for (const auto& info : model_.classes) {
        if (info->origin.module != nullptr || !info->origin.exported) {
            continue;
        }
        for (bool ofMessages : {false, true}) {
            if (!info->isProtocol || ofMessages) {
                new llvm::GlobalVariable(*module_, builder_.getInt8Ty(), true, llvm::GlobalValue::ExternalLinkage, builder_.getInt8(0), layoutSymbol(info.get(), ofMessages));
            }
        }
        if (info->isProtocol) {
            continue;
        }
        for (const std::vector<sema::MessageInfo*>* messages : {&info->methodList, &info->classMethodList}) {
            for (const sema::MessageInfo* message : *messages) {
                if (!isDispatched(message)) {
                    continue;
                }
                llvm::Function* function = dispatchFunction(info.get(), message);
                builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
                llvm::Value* cls = function->getArg(0);
                if (message->isInstance) {
                    cls = builder_.CreateLoad(builder_.getPtrTy(), cls, "isa");
                }
                forwardTo(slotOf(cls, info.get(), message), function);
            }
        }
    }
}

llvm::Function* Generator::dispatchFunction(const sema::ClassInfo* info, const sema::MessageInfo* message)
{
    const std::string name = dispatchSymbol(info, message);
    llvm::Function* existing = module_->getFunction(name);
    return existing != nullptr ? existing : llvm::Function::Create(calledType(message), llvm::GlobalValue::ExternalLinkage, name, module_.get());
}

// An @[async] message is entered at its `.start`, which answers the task.
llvm::FunctionType* Generator::calledType(const sema::MessageInfo* message)
{
    llvm::FunctionType* type = methodType(message);
    return message->isAsync ? llvm::FunctionType::get(builder_.getPtrTy(), type->params(), false) : type;
}

// The implementation of `message`, one of `info`'s, that the class object `cls` has.
llvm::Value* Generator::slotOf(llvm::Value* cls, const sema::ClassInfo* info, const sema::MessageInfo* message)
{
    if (!message->isInstance) {
        return classTableEntry(cls, abi::classTableFirstMessage + static_cast<uint32_t>(info->classSlotOf(message->selector)), "imp");
    }
    uint64_t offset = abi::classVtableOffset + static_cast<uint64_t>(info->slotOf(message->selector)) * 8;
    return builder_.CreateLoad(builder_.getPtrTy(), builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), cls, offset), "imp");
}

// Ends `function` by calling `target` with its own arguments.
void Generator::forwardTo(llvm::Value* target, llvm::Function* function)
{
    std::vector<llvm::Value*> args;
    for (llvm::Argument& argument : function->args()) {
        args.push_back(&argument);
    }
    llvm::CallInst* call = builder_.CreateCall(function->getFunctionType(), target, args);
    call->setTailCall();
    if (function->getReturnType()->isVoidTy()) {
        builder_.CreateRetVoid();
    }
    else {
        builder_.CreateRet(call);
    }
}

// For a witness table: what `info` inherits from another DLL, looked up in its vtable.
llvm::Function* Generator::inheritedThunk(const sema::MessageInfo* message, const sema::ClassInfo* info)
{
    const std::string name = "bob." + info->unitName + "." + info->name + ".inherited." + sema::selectorSymbol(message->selector);
    if (llvm::Function* existing = module_->getFunction(name)) {
        return existing;
    }
    llvm::Function* thunk = llvm::Function::Create(calledType(message), llvm::GlobalValue::InternalLinkage, name, module_.get());
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", thunk));
    forwardTo(slotOf(classGlobals_.at(info), info, message), thunk);
    builder_.restoreIP(savedPoint);
    return thunk;
}

// The class of another DLL a send of `message` to an `info` finds it in, which then dispatches it (dispatchFunction).
const sema::ClassInfo* Generator::dllClassWith(const sema::ClassInfo* info, const sema::MessageInfo* message) const
{
    const sema::ClassInfo* found = info != nullptr && isDispatched(message) ? info->classWith(message) : nullptr;
    return inOtherDll(found) ? found : nullptr;
}

// A later version of a DLL may give `info` another implementation than the one seen here.
bool Generator::changesInDll(const sema::ClassInfo* info, const sema::MessageInfo* message) const
{
    return !shared_.dllUnits.empty() && info != nullptr && message != nullptr && isDispatched(message) && info->mayChangeInDll(message);
}

// BobClass::classTable (objectModel.h).
llvm::Constant* Generator::emitClassTable(const sema::ClassInfo* info)
{
    llvm::Type* ptr = builder_.getPtrTy();
    llvm::Constant* none = llvm::ConstantPointerNull::get(builder_.getPtrTy());
    // A bob DLL looks every class-side message up here for its importers, private subclasses' too.
    const bool isShared = shared_.exportUnit;
    if (info->superclass == nullptr && info->subclasses.empty() && info->openBelow == nullptr && !isShared) {
        return none;
    }
    const bool linksLater = inheritsFromDll(info);
    // Reached through a class value of a superclass that runs anywhere, which says nothing of this class's executor.
    const auto isGuarded = [&](const sema::ClassInfo* above) { return info->executor != nullptr && above != nullptr && above->executor == nullptr; };
    llvm::Function* fields = initFunctions_.at(info);
    std::vector<llvm::Constant*> slots{isGuarded(info->superclass) ? executorThunk(fields, info->executor, info->name) : fields, initsFunctions_.at(info)};
    for (const std::string& selector : info->classSlots) {
        const sema::ClassInfo* first = info;
        while (first->superclass != nullptr && first->superclass->classSlotOf(selector) >= 0) {
            first = first->superclass;
        }
        const std::vector<const sema::ClassInfo*> family = first->withSubclasses();
        const auto implementations = std::count_if(family.begin(), family.end(), [&](const sema::ClassInfo* each) { return each->classMethods.count(selector) != 0; });
        const sema::MessageInfo* message = info->lookupClassSide(selector);
        // Another module may send any message it declares through the table.
        const bool isElsewhere = first->origin.module != nullptr;
        const bool isOpen = isElsewhere || std::any_of(family.begin(), family.end(), [&](const sema::ClassInfo* each) {
            const sema::MessageInfo* answer = each->lookupClassSide(selector);
            return answer != nullptr && answer->isOpen;
        });
        const bool isLinked = changesInDll(info, message);
        if ((implementations == 1 && !isOpen && !isShared) || isLinked || functions_.count(message) == 0) {
            slots.push_back(none);
        }
        else if (isGuarded(first) && message->executor != nullptr) {
            slots.push_back(executorThunk(functions_.at(message), info->executor, info->name + " " + selector));
        }
        else {
            slots.push_back(callee(message));
        }
    }
    llvm::ArrayType* type = llvm::ArrayType::get(ptr, slots.size());
    auto table = new llvm::GlobalVariable(*module_, type, !linksLater, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(type, slots),
                                          "classTable." + info->unitName + "." + info->name);
    table->setExternallyInitialized(linksLater);
    return table;
}

llvm::Value* Generator::classTableEntry(llvm::Value* cls, uint32_t slot, const char* name)
{
    // Constant data, in a class that never changes.
    llvm::MDNode* invariant = llvm::MDNode::get(context_, {});
    llvm::LoadInst* table = builder_.CreateLoad(builder_.getPtrTy(), builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), cls, abi::classTableOffset), "classTable");
    table->setMetadata(llvm::LLVMContext::MD_invariant_load, invariant);
    llvm::LoadInst* entry = builder_.CreateLoad(builder_.getPtrTy(), builder_.CreateConstInBoundsGEP1_64(builder_.getPtrTy(), table, slot), name);
    entry->setMetadata(llvm::LLVMContext::MD_invariant_load, invariant);
    return entry;
}

// The class a class-side send is sent to: `self` and `super` may be a subclass of the one they're written in.
llvm::Value* Generator::receivingClass(const Node* receiver, const sema::SendInfo& send)
{
    if (sema::isClassValue(model_.typeOf(receiver))) {
        return emitAs(receiver, nullptr);
    }
    if (const sema::LocalInfo* self = model_.localOf(receiver)) {
        return builder_.CreateLoad(builder_.getPtrTy(), addressOf(self), "self");
    }
    return classGlobals_.at(send.classInfo != nullptr ? send.classInfo : sema::canonical(model_.typeOf(receiver)->instance)->classInfo);
}

// `Point x: 4 y: 7`: evaluate the arguments, allocate, store the passed fields,
// then run the other fields' initializers and each class's `init`.
llvm::Value* Generator::emitConstruct(const KeywordSend* send, const sema::SendInfo& info, llvm::Value* place)
{
    llvm::Value* cls = info.ofReceivingClass || sema::isClassValue(model_.typeOf(send->receiver)) ? receivingClass(send->receiver, info) : nullptr;
    if (!info.ofReceivingClass) {
        cls = nullptr;
    }
    std::vector<llvm::Value*> values;
    uint64_t passed = 0;
    for (size_t i = 0; i < send->arguments.size(); ++i) {
        values.push_back(emitOwnedAs(send->arguments[i], info.fields[i]->type));
        passed |= uint64_t(1) << info.fields[i]->index;
    }
    llvm::Value* object = place;
    if (object == nullptr) {
        object = builder_.CreateCall(allocFunction_, {cls != nullptr ? cls : classGlobals_.at(info.classInfo)}, "object");
    }
    else {
        initializeObjectHeader(object, info.classInfo);
    }
    for (size_t i = 0; i < values.size(); ++i) {
        initializeHeld(fieldAddress(object, info.fields[i]), values[i], info.fields[i]->type, info.fields[i]->ownership);
    }
    if (cls != nullptr) {
        llvm::Value* fields = classTableEntry(cls, abi::classTableFields, "fields");
        llvm::Value* inits = classTableEntry(cls, abi::classTableInits, "inits");
        builder_.CreateCall(initFunctions_.at(info.classInfo)->getFunctionType(), fields, {object, builder_.getInt64(passed)});
        builder_.CreateCall(initsFunctions_.at(info.classInfo)->getFunctionType(), inits, {object});
        return object;
    }
    builder_.CreateCall(initFunctions_.at(info.classInfo), {object, builder_.getInt64(passed)});
    builder_.CreateCall(initsFunctions_.at(info.classInfo), {object});
    return object;
}

void Generator::allocateStackObjects(const sema::MessageInfo* message, const sema::BlockInfo* block)
{
    const auto found = stackObjectsOf_.find(block != nullptr ? static_cast<const void*>(block) : message);
    if (found == stackObjectsOf_.end()) {
        return;
    }
    for (const auto& [id, stackObject] : found->second) {
        const sema::StackObject& object = *stackObject;
        StackSlot slot;
        dependOnLayout(object.classInfo, false);
        slot.object = entryAlloca(objectType(object.classInfo), object.local->name + ".stack");
        slot.object->setAlignment(llvm::Align(16));
        slot.built = entryAlloca(builder_.getInt1Ty(), object.local->name + ".built");
        slot.classInfo = object.classInfo;
        slot.local = object.local;
        builder_.CreateStore(builder_.getFalse(), slot.built);
        stackSlots_[id] = slot;
    }
}

// A stack object's header: its class, and the immortal flag so retain/release
// on it do nothing. If the slot already holds an object from an earlier pass of
// a loop, that object's fields are released first.
void Generator::initializeObjectHeader(llvm::Value* object, const sema::ClassInfo* info)
{
    for (const auto& [id, slot] : stackSlots_) {
        if (slot.object != object || loops_.empty()) {
            continue;
        }
        llvm::BasicBlock* drop = llvm::BasicBlock::Create(context_, "stack.drop", function_);
        llvm::BasicBlock* build = llvm::BasicBlock::Create(context_, "stack.build", function_);
        builder_.CreateCondBr(builder_.CreateLoad(builder_.getInt1Ty(), slot.built), drop, build);
        builder_.SetInsertPoint(drop);
        builder_.CreateCall(destroyFunctions_.at(info), {object});
        builder_.CreateBr(build);
        builder_.SetInsertPoint(build);
    }
    uint64_t size = module_->getDataLayout().getTypeAllocSize(objectType(info));
    builder_.CreateMemSet(object, builder_.getInt8(0), size, llvm::MaybeAlign(16));
    builder_.CreateStore(classGlobals_.at(info), object);
    builder_.CreateStore(builder_.getInt32(1), builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), object, 8));
    builder_.CreateStore(builder_.getInt32(bobObjectImmortal | bobObjectStack), builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), object, 12));
}

llvm::Value* Generator::emitStackObject(const Node* statement, const sema::StackObject& object)
{
    const StackSlot& slot = stackSlots_.at(statement->id);
    llvm::Value* place = slot.object;
    const sema::SendInfo* send = model_.sendOf(object.allocation);
    if (send != nullptr && send->kind == SendKind::constructObject) {
        emitConstruct(static_cast<const KeywordSend*>(object.allocation), *send, place);
    }
    else {
        initializeObjectHeader(place, object.classInfo);
        builder_.CreateCall(initFunctions_.at(object.classInfo), {place, builder_.getInt64(0)});
        builder_.CreateCall(initsFunctions_.at(object.classInfo), {place});
    }
    builder_.CreateStore(builder_.getTrue(), slot.built);
    return place;
}

void Generator::destroyStackObjects()
{
    for (const auto& [id, slot] : stackSlots_) {
        llvm::BasicBlock* drop = llvm::BasicBlock::Create(context_, "stack.release", function_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "stack.done", function_);
        builder_.CreateCondBr(builder_.CreateLoad(builder_.getInt1Ty(), slot.built), drop, done);
        builder_.SetInsertPoint(drop);
        builder_.CreateCall(destroyFunctions_.at(slot.classInfo), {slot.object});
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
    }
}

// The generated `copy`: a new object of the same class with the same field
// values (references shared, so each one is retained), then `init`.
// A field's getter or setter as a function, for a protocol's witness table:
// parameters arrive borrowed, a result leaves owned.
void Generator::emitFieldAccessor(const sema::MessageInfo* message)
{
    const sema::FieldInfo* field = message->accessorField;
    function_ = functions_.at(message);
    // An imported superclass's field is declared in another file.
    bool ownField = field->decl != nullptr && field->owner != nullptr && field->owner->origin.module == nullptr;
    if (ownField || message->owner->decl != nullptr) {
        const SourceRange at = ownField ? field->decl->nameRange : message->owner->decl->nameRange;
        describeFunction(function_, debugName(message), at, true);
        locateAt(at);
    }
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));
    llvm::Value* address = fieldAddress(function_->getArg(0), field);
    if (message->params.empty()) {
        llvm::Value* value = nullptr;
        if (field->ownership != sema::Ownership::strong) {
            value = loadHeld(address, field->type, field->ownership, field->name);
        }
        else if (field->isAtomic) {
            value = atomicLoad(address, field->type);
        }
        else {
            value = builder_.CreateLoad(llvmType(field->type), address);
            if (sema::needsCleanup(field->type)) {
                retainValue(value, field->type);
            }
        }
        builder_.CreateRet(value);
        return;
    }
    llvm::Value* value = function_->getArg(1);
    if (sema::needsCleanup(field->type)) {
        retainValue(value, field->type);
    }
    if (field->isAtomic) {
        atomicStore(value, address);
    }
    else {
        storeHeld(address, value, field->type, field->ownership);
    }
    builder_.CreateRetVoid();
}

void Generator::emitCopy(const sema::MessageInfo* message)
{
    const sema::ClassInfo* info = message->owner;
    function_ = functions_.at(message);
    if (info->decl != nullptr) {
        describeFunction(function_, debugName(message), info->decl->nameRange, true);
        locateAt(info->decl->nameRange);
    }
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));
    llvm::Value* self = function_->getArg(0);
    // Reached only through a base class whose own fields are all shareable (design §10.4 stage 5).
    if (message->copyShares != nullptr) {
        llvm::Type* ptr = builder_.getPtrTy();
        builder_.CreateCall(runtimeFunction("bobShareableCopyTrap", builder_.getVoidTy(), {ptr, ptr}),
                            {builder_.CreateGlobalString(info->name, "copy.class"), builder_.CreateGlobalString(message->copyShares->name, "copy.field")});
        builder_.CreateUnreachable();
        return;
    }
    if (message->copyDestroys != nullptr) {
        llvm::Type* ptr = builder_.getPtrTy();
        builder_.CreateCall(runtimeFunction("bobDestroyCopyTrap", builder_.getVoidTy(), {ptr, ptr}),
                            {builder_.CreateGlobalString(info->name, "copy.class"), builder_.CreateGlobalString(message->copyDestroys->name, "copy.destroys")});
        builder_.CreateUnreachable();
        return;
    }
    llvm::Value* copy = builder_.CreateCall(allocFunction_, {classGlobals_.at(info)}, "copy");
    uint64_t size = module_->getDataLayout().getTypeAllocSize(objectType(info));
    if (size > abi::objectHeaderSize) {
        builder_.CreateMemCpy(builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), copy, abi::objectHeaderSize), llvm::MaybeAlign(8),
                              builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), self, abi::objectHeaderSize), llvm::MaybeAlign(8),
                              size - abi::objectHeaderSize);
    }
    // The copy is a new object: nobody is inside it yet.
    if (info->isShareable) {
        builder_.CreateMemSet(builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), copy, abi::objectHeaderSize), builder_.getInt8(0),
                              abi::shareableTurnSize, llvm::MaybeAlign(8));
    }
    // Other tasks may be using the original: atomic fields are read atomically, and each
    // mutex value is copied while holding its lock (the copy gets fresh locks).
    llvm::Type* ptr = builder_.getPtrTy();
    for (const sema::FieldInfo& field : info->fields) {
        if (field.isAtomic) {
            builder_.CreateStore(atomicLoad(fieldAddress(self, &field), field.type), fieldAddress(copy, &field));
        }
        else if (field.isMutex) {
            builder_.CreateMemSet(mutexAddress(copy, &field), builder_.getInt8(0), abi::mutexSize, llvm::MaybeAlign(8));
            llvm::Value* name = builder_.CreateGlobalString(field.name, "mutex.name");
            builder_.CreateCall(runtimeFunction("bobMutexLock", builder_.getVoidTy(), {ptr, ptr}), {mutexAddress(self, &field), name});
            llvm::Value* value = builder_.CreateLoad(llvmType(field.type), fieldAddress(self, &field));
            retainValue(value, field.type);
            builder_.CreateStore(value, fieldAddress(copy, &field));
            builder_.CreateCall(runtimeFunction("bobMutexUnlock", builder_.getVoidTy(), {ptr}), {mutexAddress(self, &field)});
        }
        else if (field.isSpinLock) {
            // Plain data: a copy taken with interrupts off; the copy's lock starts free.
            builder_.CreateStore(builder_.getInt64(0), mutexAddress(copy, &field));
            llvm::Value* name = builder_.CreateGlobalString(field.name, "spinLock.name");
            llvm::Value* flags = builder_.CreateCall(runtimeFunction("bobSpinLock", builder_.getInt64Ty(), {ptr, ptr}), {mutexAddress(self, &field), name});
            builder_.CreateStore(builder_.CreateLoad(llvmType(field.type), fieldAddress(self, &field)), fieldAddress(copy, &field));
            builder_.CreateCall(runtimeFunction("bobSpinUnlock", builder_.getVoidTy(), {ptr, builder_.getInt64Ty()}), {mutexAddress(self, &field), flags});
        }
        else if (field.isHidden) {
            // A fresh work item: the original's may be queued.
            builder_.CreateStore(llvm::Constant::getNullValue(llvmType(field.type)), fieldAddress(copy, &field));
        }
        else if (sema::needsCleanup(field.type)) {
            copyHeld(builder_.CreateLoad(llvmType(field.type), fieldAddress(copy, &field)), field.type, field.ownership);
        }
    }
    builder_.CreateCall(initsFunctions_.at(info), {copy});
    builder_.CreateRet(copy);
}

// ---------------------------------------------------------------------------
// reference counting: variables and fields own their reference; parameters are
// borrowed; call results are owned. Owned values used only for the duration
// of a statement are "temporaries", released when the statement ends.

bool Generator::producesOwned(const Node* node) const
{
    if (!sema::needsCleanup(model_.typeOf(node)) || heldReceivers_.count(node) != 0 || borrowedReads_.count(node) != 0) {
        return false;
    }
    // Embedded compile-time values are immortal constants or built fresh (+1).
    if (model_.compileTimeNodes.count(node->id) != 0 || model_.constantRefs.count(node->id) != 0) {
        return true;
    }
    if (node->kind == NodeKind::identifier) {
        if (model_.selfFieldRefs.count(node->id) != 0) {
            return true;
        }
        const sema::LocalInfo* local = model_.localOf(node);
        return local != nullptr && ((local->captured && !isStackOnly(local)) || local->ownership != sema::Ownership::strong ||
                                    model_.heldReads.count(node->id) != 0);
    }
    if (node->kind == NodeKind::selfExpr) {
        const sema::LocalInfo* self = model_.localOf(node);
        return self != nullptr && self->captured;
    }
    if (node->kind == NodeKind::fieldAccess || node->kind == NodeKind::blockLiteral || node->kind == NodeKind::interpolatedString ||
        node->kind == NodeKind::ifExpr || node->kind == NodeKind::caseExpr) {
        return true;
    }
    if (node->kind == NodeKind::attributedExpr) {
        return producesOwned(static_cast<const AttributedExpr*>(node)->expression);
    }
    return model_.sendOf(node) != nullptr;
}

llvm::Value* Generator::emitOwnedAs(const Node* expression, const Type* target)
{
    llvm::Value* value = emit(expression);
    if (sema::needsCleanup(model_.typeOf(expression)) && !producesOwned(expression) && !isStackOnlyValue(expression)) {
        retainValue(value, model_.typeOf(expression));
    }
    return convertValue(expression, value, target);
}

void Generator::storeReference(llvm::Value* address, llvm::Value* owned, const Type* type)
{
    if (!sema::needsCleanup(type)) {
        builder_.CreateStore(owned, address);
        return;
    }
    llvm::Value* old = builder_.CreateLoad(llvmType(type), address, "old");
    builder_.CreateStore(owned, address);
    releaseValue(old, type);
}

bool Generator::isStackOnly(const sema::LocalInfo* local) const
{
    return local != nullptr && model_.stackOnlyLocals.count(local) != 0;
}

bool Generator::isStackOnlyValue(const Node* expression) const
{
    while (auto attributed = nodeCast<AttributedExpr>(expression)) {
        expression = attributed->expression;
    }
    if (expression == nullptr || expression->kind != NodeKind::identifier || model_.selfFieldRefs.count(expression->id) != 0) {
        return false;
    }
    return isStackOnly(model_.localOf(expression));
}

void Generator::storeLocal(const sema::LocalInfo* local, llvm::Value* owned)
{
    if (isStackOnly(local)) {
        builder_.CreateStore(owned, addressOf(local));
        return;
    }
    storeHeld(addressOf(local), owned, local->type, local->ownership);
}

void Generator::flushTemporaries(size_t mark)
{
    if (blockTerminated()) {
        temporaries_.resize(std::min(mark, temporaries_.size()));
        return;
    }
    while (temporaries_.size() > mark) {
        releaseValue(temporaries_.back().value, temporaries_.back().type);
        temporaries_.pop_back();
    }
}

void Generator::releaseLocals()
{
    for (const auto& [contract, frame] : contractFrames_) {
        builder_.CreateCall(contractFunction(contract, 2), {frame});
    }
    for (const auto& [local, slot] : llvm::reverse(slots_)) {
        if (frameLocals_.count(local) != 0) {
            continue;
        }
        if (isBoxed(local)) {
            // The box releases the value when the last closure sharing it lets go.
            builder_.CreateCall(releaseFunction_, {builder_.CreateLoad(builder_.getPtrTy(), slot)});
            continue;
        }
        if (sema::needsCleanup(local->type) && !local->isParameter && !isStackOnly(local) && borrowedLocals_.count(local) == 0) {
            dropHeld(builder_.CreateLoad(llvmType(local->type), slot), local->type, local->ownership);
        }
    }
    destroyStackObjects();
}

void Generator::openScope(const void* key)
{
    scopes_.push_back({key, {}});
    openDebugScope();
}

void Generator::closeScope()
{
    if (!blockTerminated()) {
        cleanScope(scopes_.size() - 1, nullptr);
    }
    llvm::DIScope* closed = scopes_.back().debug;
    scopes_.pop_back();
    closeDebugScope(closed);
}

void Generator::pushLoop(llvm::BasicBlock* breakTarget, llvm::BasicBlock* continueTarget)
{
    loops_.push_back({breakTarget, continueTarget, scopes_.size()});
}

// A scope's variables are zero again once it's cleaned, so a later exit (or the
// function's own release of its variables) finds nothing left to release.
void Generator::cleanScope(size_t index, const FailingExit* failing)
{
    const void* key = scopes_[index].key;
    std::vector<const DeferStmt*> defers = scopes_[index].defers;
    for (auto it = defers.rbegin(); it != defers.rend(); ++it) {
        emitDefer(*it, failing);
    }
    if (key == nullptr) {
        return;
    }
    for (auto it = functionLocals_.rbegin(); it != functionLocals_.rend(); ++it) {
        const sema::LocalInfo* local = *it;
        if (local->scope != key) {
            continue;
        }
        for (auto& [id, slot] : stackSlots_) {
            if (slot.local != local) {
                continue;
            }
            llvm::BasicBlock* drop = llvm::BasicBlock::Create(context_, "scope.destroy", function_);
            llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "scope.destroyed", function_);
            builder_.CreateCondBr(builder_.CreateLoad(builder_.getInt1Ty(), slot.built), drop, done);
            builder_.SetInsertPoint(drop);
            builder_.CreateCall(destroyFunctions_.at(slot.classInfo), {slot.object});
            builder_.CreateStore(builder_.getFalse(), slot.built);
            builder_.CreateBr(done);
            builder_.SetInsertPoint(done);
        }
        auto slot = slots_.find(local);
        if (slot == slots_.end() || local->isParameter || frameLocals_.count(local) != 0) {
            continue;
        }
        // A boxed variable: the frame lets go of its box (closures keep their own reference);
        // a scope that can run again gets a fresh one.
        if (isBoxed(local)) {
            if (!sema::needsCleanup(local->type)) {
                continue;
            }
            if (index == 0) {
                builder_.CreateCall(releaseFunction_, {builder_.CreateLoad(builder_.getPtrTy(), slot->second)});
                builder_.CreateStore(llvm::ConstantPointerNull::get(builder_.getPtrTy()), slot->second);
            }
            else {
                allocateBox(local);
            }
            continue;
        }
        // A block on the stack reads it in place, possibly later: it lives until the function returns.
        if (model_.stackCapturedLocals.count(local) != 0 || isStackOnly(local) || borrowedLocals_.count(local) != 0 || !sema::needsCleanup(local->type)) {
            continue;
        }
        llvm::Type* type = llvmType(local->type);
        dropHeld(builder_.CreateLoad(type, slot->second), local->type, local->ownership);
        builder_.CreateStore(llvm::Constant::getNullValue(type), slot->second);
    }
}

void Generator::leaveScopes(size_t depth, const FailingExit* failing)
{
    size_t group = groups_.size();
    for (size_t i = scopes_.size(); i-- > depth;) {
        cleanScope(i, failing);
        while (group > 0 && groups_[group - 1].scopes >= i) {
            leaveGroup(groups_[--group]);
        }
    }
    if (depth == 0) {
        while (group > 0) {
            leaveGroup(groups_[--group]);
        }
    }
}

// Every exit from a function: leave its open scopes, release pending temporaries
// (they stay listed for other paths) and owned locals, then return.
void Generator::emitReturn(llvm::Value* value, bool runPost)
{
    leaveScopes(0, failingExit_);
    for (auto it = temporaries_.rbegin(); it != temporaries_.rend(); ++it) {
        releaseValue(it->value, it->type);
    }
    if (inContractFunction_ && block_ == nullptr) {
        emitContractExit(ContractStatus::returned, value);
        return;
    }
    // A guard leaving the message from an inherited contract: the turn is no longer in it.
    if (contractTurn_ != nullptr && block_ == nullptr) {
        builder_.CreateCall(runtimeFunction("bobTurnContract", builder_.getVoidTy(), {builder_.getPtrTy(), builder_.getInt32Ty()}),
                            {contractTurn_, builder_.getInt32(static_cast<uint32_t>(-1))});
    }
    // The message's post checks the result before the locals are released (emitPost).
    if (runPost && postBlock_ != nullptr && block_ == nullptr) {
        if (value != nullptr) {
            builder_.CreateStore(value, resultSlot_);
        }
        builder_.CreateBr(postBlock_);
        return;
    }
    releaseLocals();
    if (value != nullptr) {
        builder_.CreateRet(value);
    }
    else {
        builder_.CreateRetVoid();
    }
}

void Generator::beginFunction(llvm::Function* function, const sema::MessageInfo* message, const std::vector<sema::LocalInfo*>& locals)
{
    function_ = function;
    message_ = message;
    block_ = nullptr;
    environment_ = nullptr;
    slots_.clear();
    loops_.clear();
    inlinedExits_.clear();
    scopes_.clear();
    failingExit_ = nullptr;
    functionLocals_.assign(locals.begin(), locals.end());
    groups_.clear();
    temporaries_.clear();
    contractFrames_.clear();
    frameLocals_.clear();
    inContractFunction_ = false;
    contractResult_ = nullptr;
    contractTurn_ = nullptr;
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));
    createSlots(locals);
    stackSlots_.clear();
    allocateStackObjects(message, nullptr);
}

llvm::Type* Generator::llvmType(const Type* type)
{
    type = sema::canonical(type);
    switch (type->kind) {
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::character:
    case TypeKind::ioPort:
        return builder_.getIntNTy(type->bits);
    case TypeKind::set:
        return sema::isBitSet(type) ? static_cast<llvm::Type*>(builder_.getIntNTy(type->bits)) : builder_.getPtrTy();
    case TypeKind::string:
    case TypeKind::stringView:
        return stringType();
    case TypeKind::array:
    case TypeKind::dictionary:
    case TypeKind::hashtable:
        return builder_.getPtrTy();
    case TypeKind::fixedArray:
        return llvm::ArrayType::get(llvmType(type->inner), type->count);
    case TypeKind::voidType:
        return builder_.getVoidTy();
    case TypeKind::boolType:
        return builder_.getInt1Ty();
    case TypeKind::integer:
        return builder_.getIntNTy(type->bits);
    case TypeKind::real:
        return type->bits == 32 ? builder_.getFloatTy() : builder_.getDoubleTy();
    case TypeKind::vector:
        return llvm::FixedVectorType::get(llvmType(type->inner), static_cast<unsigned>(type->count));
    case TypeKind::record:
        return structType(type->record);
    case TypeKind::payloadEnum: {
        // `{ tag, [n x iA] }`: A the strictest payload alignment, so the payload area starts
        // and ends where sema's layout puts it; each member's payload is read through its address.
        uint64_t align = std::max<uint64_t>(sema::payloadAlignment(type->enumInfo), 1);
        uint64_t units = (sema::payloadSize(type->enumInfo) + align - 1) / align;
        return llvm::StructType::get(context_, {builder_.getIntNTy(type->bits),
                                                llvm::ArrayType::get(builder_.getIntNTy(static_cast<unsigned>(align * 8)), units)});
    }
    case TypeKind::block:
        return blockValueType();
    case TypeKind::optional:
        if (sema::isValueOptional(type)) {
            return llvm::StructType::get(context_, {builder_.getInt1Ty(), llvmType(type->inner)});
        }
        return builder_.getPtrTy();
    case TypeKind::slice:
        return llvm::StructType::get(context_, {builder_.getPtrTy(), builder_.getInt64Ty()});
    case TypeKind::classType:
    case TypeKind::classObject:
    case TypeKind::reflector:
    case TypeKind::cpu:
    case TypeKind::target:
    case TypeKind::interrupts:
    case TypeKind::console:
    case TypeKind::clock:
    case TypeKind::thread:
    case TypeKind::executor:
    case TypeKind::task:
    case TypeKind::taskGroup:
    case TypeKind::taskPool:
    case TypeKind::semaphore:
    case TypeKind::pointer:
    case TypeKind::cFunction:
    case TypeKind::opaque:
    case TypeKind::nilType:
    case TypeKind::blockToInfer:
    case TypeKind::placeholder:
    case TypeKind::meta:
    case TypeKind::error:
        return builder_.getPtrTy();
    }
    return builder_.getPtrTy();
}

llvm::StructType* Generator::structType(const sema::RecordInfo* record)
{
    auto it = structs_.find(record);
    if (it != structs_.end()) {
        return it->second;
    }
    if (record->isTuple) {
        std::vector<llvm::Type*> elements;
        std::vector<unsigned> slots;
        for (const sema::FieldInfo& field : record->fields) {
            slots.push_back(static_cast<unsigned>(elements.size()));
            elements.push_back(llvmType(field.type));
        }
        llvm::StructType* tuple = llvm::StructType::get(context_, elements);
        structs_[record] = tuple;
        recordSlots_[record] = std::move(slots);
        return tuple;
    }
    llvm::StructType* type = llvm::StructType::create(context_, "record." + record->name);
    structs_[record] = type;
    // `@[align: n]` becomes a zero-size `[0 x <n x i8>]` member (LLVM aligns a
    // vector to its size): before a field to align its offset, at the end to
    // align the record. The layout then follows C rules, as sema computes it.
    auto marker = [&](uint64_t align) { return llvm::ArrayType::get(llvm::FixedVectorType::get(builder_.getInt8Ty(), static_cast<unsigned>(align)), 0); };
    std::vector<llvm::Type*> fields;
    std::vector<unsigned> slots;
    // A union is its bytes as integers, and every field is reached at offset 0 through the union's address
    // (unionField). A field's own type may have padding, which a copy by value drops, with what another field holds there.
    if (record->isUnion && !record->fields.empty()) {
        const uint64_t align = sema::alignmentOf(record->type);
        const uint64_t unit = std::min<uint64_t>(align, 8);
        fields.push_back(llvm::ArrayType::get(builder_.getIntNTy(static_cast<unsigned>(unit * 8)), sema::sizeOf(record->type) / unit));
        if (align > unit) {
            fields.push_back(marker(align));
        }
        type->setBody(fields, false);
        recordSlots_[record] = std::vector<unsigned>(record->fields.size(), 0);
        return type;
    }
    for (const sema::FieldInfo& field : record->fields) {
        // A bit-field in the previous one's unit: the same member.
        if (field.continuesUnit) {
            slots.push_back(slots.back());
            continue;
        }
        if (field.align > 1) {
            fields.push_back(marker(field.align));
        }
        slots.push_back(static_cast<unsigned>(fields.size()));
        fields.push_back(llvmType(field.type));
    }
    if (record->align > 1) {
        fields.push_back(marker(record->align));
    }
    type->setBody(fields, record->packed);
    recordSlots_[record] = std::move(slots);
    return type;
}

unsigned Generator::recordSlot(const sema::RecordInfo* record, size_t index)
{
    structType(record);
    return recordSlots_.at(record)[index];
}

void Generator::declareMessage(const sema::MessageInfo* message)
{
    bool imported = message->imported || (message->owner != nullptr && message->owner->origin.module != nullptr);
    bool exported = message->origin.exported || (message->owner != nullptr && message->owner->origin.exported);
    auto linkage = message->owner != nullptr && message->owner->isShared ? llvm::GlobalValue::LinkOnceODRLinkage
                   : imported || exported                                ? llvm::GlobalValue::ExternalLinkage
                                                                         : llvm::GlobalValue::InternalLinkage;
    if (message->externImport) {
        // Every unit that sees a C import makes its own wrapper (codegenExtern.cpp).
        linkage = llvm::GlobalValue::InternalLinkage;
    }
    llvm::Function* function = llvm::Function::Create(methodType(message), linkage, message->symbolName, module_.get());
    mergeCopies(function);
    unsigned offset = message->self != nullptr ? 1 : 0;
    if (message->self != nullptr) {
        function->getArg(0)->setName("self");
    }
    for (size_t i = 0; i < message->params.size(); ++i) {
        function->getArg(static_cast<unsigned>(i) + offset)->setName(message->params[i]->name);
    }
    if (message->slotFailureType != nullptr) {
        function->getArg(static_cast<unsigned>(function->arg_size() - 1))->setName("failure");
    }
    functions_[message] = function;
    if (message->isAsync) {
        auto startType = llvm::FunctionType::get(builder_.getPtrTy(), function->getFunctionType()->params(), false);
        asyncStarts_[message] = llvm::Function::Create(startType, linkage, message->symbolName + ".start", module_.get());
        mergeCopies(asyncStarts_[message]);
    }
}

// A message the core gives a body: each module that sends it has its own copy, made once everything else is.
llvm::Function* Generator::coreFunction(const sema::MessageInfo* message)
{
    const auto known = functions_.find(message);
    if (known != functions_.end()) {
        return known->second;
    }
    std::vector<llvm::Type*> types{llvmType(message->self->type)};
    for (const sema::LocalInfo* param : message->params) {
        types.push_back(llvmType(param->type));
    }
    llvm::Function* function = llvm::Function::Create(llvm::FunctionType::get(llvmType(message->returnType), types, false),
                                                      llvm::GlobalValue::InternalLinkage, message->symbolName, module_.get());
    function->addFnAttr(llvm::Attribute::AlwaysInline);
    functions_[message] = function;
    coreMessages_.push_back(message);
    return function;
}

void Generator::emitCoreMessages()
{
    // Their source isn't the user's file, so they have no debug info: a debugger steps over them.
    std::unique_ptr<DebugInfo> debug = std::move(debug_);
    builder_.SetCurrentDebugLocation(llvm::DebugLoc());
    // Emitting one can add another that it sends.
    for (size_t i = 0; i < coreMessages_.size(); ++i) {
        emitMessage(coreMessages_[i]);
    }
    debug_ = std::move(debug);
}

llvm::Function* Generator::callee(const sema::MessageInfo* message) const
{
    return message->isAsync ? asyncStarts_.at(message) : functions_.at(message);
}

// A direct, vtable or protocol call of an instance message, `args` starting with self.
llvm::Value* Generator::emitInstanceCall(const sema::SendInfo& send, llvm::Value* self, const std::vector<llvm::Value*>& args)
{
    if (send.kind == SendKind::superCall && changesInDll(send.classInfo, send.target)) {
        return builder_.CreateCall(calledType(send.target), slotOf(classGlobals_.at(send.classInfo), send.classInfo, send.target), args);
    }
    if (send.kind == SendKind::directMethodCall || send.kind == SendKind::vtableCall) {
        if (const sema::ClassInfo* elsewhere = dllClassWith(send.classInfo, send.target)) {
            return builder_.CreateCall(dispatchFunction(elsewhere, send.target), args);
        }
    }
    if (send.kind == SendKind::directMethodCall || send.kind == SendKind::superCall) {
        return builder_.CreateCall(callee(send.target), args);
    }
    // A protocol's declaration has no function of its own; an @[async] slot holds a `.start`.
    llvm::FunctionType* signature = methodType(send.target);
    if (send.target->isAsync) {
        signature = llvm::FunctionType::get(builder_.getPtrTy(), signature->params(), false);
    }
    llvm::LoadInst* isa = builder_.CreateLoad(builder_.getPtrTy(), self, "isa");
    if (send.kind == SendKind::dynamicSend) {
        dependOnLayout(send.classInfo, true);
        // Itable: the receiver class's witness table for the protocol, then the slot.
        // An object's class never changes and witness tables are constant, so
        // the loads are invariant and a loop can look the slot up once.
        llvm::MDNode* invariant = llvm::MDNode::get(context_, {});
        isa->setMetadata(llvm::LLVMContext::MD_invariant_load, invariant);
        llvm::Value* witness = builder_.CreateCall(witnessFunction(), {isa, protocolGlobal(send.classInfo)}, "witness");
        llvm::Value* entry = builder_.CreateConstInBoundsGEP1_64(builder_.getPtrTy(), witness, static_cast<uint64_t>(send.slot));
        llvm::LoadInst* imp = builder_.CreateLoad(builder_.getPtrTy(), entry, "imp");
        imp->setMetadata(llvm::LLVMContext::MD_invariant_load, invariant);
        return builder_.CreateCall(signature, imp, args);
    }
    uint64_t offset = abi::classVtableOffset + static_cast<uint64_t>(send.slot) * 8;
    llvm::Value* entry = builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), isa, offset);
    llvm::Value* imp = builder_.CreateLoad(builder_.getPtrTy(), entry, "imp");
    return builder_.CreateCall(signature, imp, args);
}

// ---------------------------------------------------------------------------
// @[shareable] objects (design §10.4 decision 6): the BobTurn after the header.

llvm::Value* Generator::turnOf(llvm::Value* object)
{
    return builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), object, abi::objectHeaderSize, "turn");
}

// "Cache at:", for the runtime's re-entry and waiting traps.
llvm::Constant* Generator::turnName(const sema::ClassInfo* info, const std::string& selector)
{
    std::string text = info->name + " " + selector;
    auto it = turnNames_.find(text);
    if (it != turnNames_.end()) {
        return it->second;
    }
    llvm::Constant* bytes = llvm::ConstantDataArray::getString(context_, text);
    auto global = new llvm::GlobalVariable(*module_, bytes->getType(), true, llvm::GlobalValue::PrivateLinkage, bytes, "turn.name");
    turnNames_[text] = global;
    return global;
}

void Generator::enterTurn(llvm::Value* object, const sema::ClassInfo* info, const std::string& selector)
{
    llvm::Type* ptr = builder_.getPtrTy();
    builder_.CreateCall(runtimeFunction("bobTurnEnter", builder_.getVoidTy(), {ptr, ptr}), {turnOf(object), turnName(info, selector)});
}

void Generator::leaveTurn(llvm::Value* object)
{
    builder_.CreateCall(runtimeFunction("bobTurnLeave", builder_.getVoidTy(), {builder_.getPtrTy()}), {turnOf(object)});
}

// What a protocol send or `perform:` reaches on a @[shareable] class: the message
// in the object's turn, since the sender's static type couldn't say it's shareable. On a
// `@[runsOn:]` class: the message, once it's known to be on that thread.
llvm::Function* Generator::turnTakingThunk(const sema::MessageInfo* message, const sema::ClassInfo* info)
{
    auto key = std::make_pair(message, info);
    auto it = turnThunks_.find(key);
    if (it != turnThunks_.end()) {
        return it->second;
    }
    llvm::Function* target = functions_.at(message);
    llvm::Function* thunk = llvm::Function::Create(target->getFunctionType(), llvm::GlobalValue::InternalLinkage,
                                                   message->symbolName + ".turn." + info->name, module_.get());
    turnThunks_[key] = thunk;
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", thunk));
    std::vector<llvm::Value*> args;
    for (llvm::Argument& argument : thunk->args()) {
        args.push_back(&argument);
    }
    if (info->executor != nullptr) {
        requireExecutor(info->executor, info->name + " " + message->selector);
    }
    else {
        enterTurn(thunk->getArg(0), info, message->selector);
    }
    llvm::Value* imp = changesInDll(info, message) ? slotOf(classGlobals_.at(info), info, message) : target;
    llvm::Value* result = builder_.CreateCall(target->getFunctionType(), imp, args);
    if (info->executor == nullptr) {
        leaveTurn(thunk->getArg(0));
    }
    if (target->getReturnType()->isVoidTy()) {
        builder_.CreateRetVoid();
    }
    else {
        builder_.CreateRet(result);
    }
    builder_.restoreIP(savedPoint);
    return thunk;
}

void Generator::emitMessage(const sema::MessageInfo* message)
{
    if (message->isCopy) {
        emitCopy(message);
        return;
    }
    if (message->accessorField != nullptr) {
        emitFieldAccessor(message);
        return;
    }
    if (message->externImport) {
        emitExternImport(message);
        return;
    }
    // As the core's other messages (emitCoreMessages): its source is no file.
    if (debug_ != nullptr && model_.isFromCore(message->origin)) {
        std::unique_ptr<DebugInfo> debug = std::move(debug_);
        builder_.SetCurrentDebugLocation(llvm::DebugLoc());
        emitMessage(message);
        debug_ = std::move(debug);
        return;
    }
    std::vector<const Type*> paramTypes;
    if (message->self != nullptr) {
        paramTypes.push_back(message->self->type);
    }
    for (const sema::LocalInfo* param : message->params) {
        paramTypes.push_back(param->type);
    }
    describeFunction(functions_.at(message), debugName(message), message->decl->selectorRange, false,
                    debugSignature(message->returnType, paramTypes, message->isMutating));
    beginFunction(functions_.at(message), message, message->locals);
    if (model_.borrowedMessages.count(message) != 0) {
        borrowedFunctions_.insert(function_);
    }
    unsigned offset = 0;
    if (message->self != nullptr) {
        if (!message->isMutating) {
            builder_.CreateStore(function_->getArg(0), slots_.lookup(message->self));
        }
        offset = 1;
    }
    for (size_t i = 0; i < message->params.size(); ++i) {
        auto slot = slots_.find(message->params[i]);
        if (slot != slots_.end()) {
            builder_.CreateStore(function_->getArg(static_cast<unsigned>(i) + offset), slot->second);
        }
    }

    // An inherited contract was checked as its own message: its self, parameters and
    // result are this message's, its pre's locals get slots here.
    for (const sema::MessageInfo* contract : message->inheritedContracts) {
        if (contract->imported) {
            openImportedContract(contract);
            continue;
        }
        std::vector<sema::LocalInfo*> own;
        for (sema::LocalInfo* local : contract->locals) {
            auto position = std::find(contract->params.begin(), contract->params.end(), local);
            if (local == contract->self) {
                slots_[local] = slots_.lookup(message->self);
            }
            else if (position != contract->params.end()) {
                auto slot = slots_.find(message->params[static_cast<size_t>(position - contract->params.begin())]);
                if (slot != slots_.end()) {
                    slots_[local] = slot->second;
                }
            }
            else {
                own.push_back(local);
            }
        }
        createSlots(own);
    }

    failureSlot_ = message->slotFailureType != nullptr ? function_->getArg(static_cast<unsigned>(function_->arg_size() - 1)) : nullptr;
    errorBlock_ = message->errorSection != nullptr && message->sectionErrorType != nullptr
                      ? llvm::BasicBlock::Create(context_, "error.section", function_)
                      : nullptr;
    postBlock_ = nullptr;
    resultSlot_ = nullptr;
    if (runsPost(message)) {
        postBlock_ = llvm::BasicBlock::Create(context_, "post", function_);
        if (message->returnType->kind != TypeKind::voidType) {
            resultSlot_ = entryAlloca(llvmType(message->returnType), "result.slot");
        }
    }
    emitPre(message);
    auto body = nodeCast<StatementGroup>(message->decl->body);
    if (body != nullptr) {
        emitStatements(body->statements);
    }
    locateEnd(message->decl->body);
    if (!blockTerminated()) {
        if (message->returnType->kind == TypeKind::voidType) {
            emitReturn(nullptr);
        }
        else {
            builder_.CreateUnreachable();
        }
    }
    emitErrorSection(message);
    emitPost(message);
    postBlock_ = nullptr;
    errorBlock_ = nullptr;
    failureSlot_ = nullptr;
    if (message->externC) {
        emitExport(message);
    }
    if (message->isInterrupt) {
        emitInterruptStub(message);
    }
    if (message->isAsync) {
        emitAsyncStart(message);
    }
}

void Generator::emitEntryPoint()
{
    // bobMain(args): the runtime passes the command-line arguments as an array of strings (borrowed).
    auto type = llvm::FunctionType::get(builder_.getInt32Ty(), {builder_.getPtrTy()}, false);
    llvm::Function* entry = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, abi::mainSymbol, module_.get());
    function_ = entry;
    describeFunction(entry, abi::mainSymbol, model_.program.main->decl->selectorRange, true);
    locateAt(model_.program.main->decl->selectorRange);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", entry));
    std::vector<llvm::Value*> args;
    // A Reflector carries nothing at runtime; declaring it is what permits reflection.
    for (const sema::LocalInfo* param : model_.program.main->params) {
        bool reflector = param->type->kind == TypeKind::reflector;
        args.push_back(reflector ? static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(builder_.getPtrTy())) : entry->getArg(0));
    }
    builder_.CreateRet(builder_.CreateCall(functions_.at(model_.program.main), args));
}

// ---------------------------------------------------------------------------
// statements

void Generator::ensureLiveBlock()
{
    if (blockTerminated()) {
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "dead", function_));
    }
}

void Generator::emitStatements(const std::vector<Node*>& statements)
{
    KeepLocation keep(builder_);
    openScope(&statements);
    for (const Node* statement : statements) {
        emitStatement(statement);
    }
    locateEnd(statements);
    closeScope();
}

void Generator::emitGroup(const Node* group)
{
    if (auto statements = nodeCast<StatementGroup>(group)) {
        emitStatements(statements->statements);
    }
}

void Generator::store(const sema::LocalInfo* local, llvm::Value* value)
{
    builder_.CreateStore(value, addressOf(local));
}

// A variable is either owned by the current function (an alloca, or a box the
// alloca points to) or captured from an enclosing one, in which case the
// block's environment holds its address or, in a heap closure, its value.
llvm::Value* Generator::addressOf(const sema::LocalInfo* local)
{
    auto slot = slots_.find(local);
    if (slot != slots_.end()) {
        if (isBoxed(local)) {
            llvm::Value* box = builder_.CreateLoad(builder_.getPtrTy(), slot->second, local->name + ".box");
            return builder_.CreateConstInBoundsGEP1_64(builder_.getInt8Ty(), box, abi::objectHeaderSize, local->name + ".boxed");
        }
        return slot->second;
    }
    const auto& captures = block_->captures;
    auto it = std::find(captures.begin(), captures.end(), local);
    unsigned index = static_cast<unsigned>(it - captures.begin());
    llvm::Value* field = builder_.CreateStructGEP(environmentType(block_), environment_, index + 3);
    if (capturedByValue(block_, local)) {
        return field;
    }
    return builder_.CreateLoad(builder_.getPtrTy(), field, local->name + ".ref");
}

llvm::AllocaInst* Generator::entryAlloca(llvm::Type* type, const std::string& name)
{
    llvm::BasicBlock& entry = function_->getEntryBlock();
    llvm::IRBuilder<> allocaBuilder(&entry, entry.begin());
    return allocaBuilder.CreateAlloca(type, nullptr, name);
}

void Generator::emitStatement(const Node* statement)
{
    ensureLiveBlock();
    locate(statement);
    size_t mark = temporaries_.size();
    switch (statement->kind) {
    case NodeKind::variableDecl: {
        auto decl = static_cast<const VariableDecl*>(statement);
        const sema::LocalInfo* local = model_.localOf(decl);
        llvm::Value* value = nullptr;
        if (auto stack = model_.stackObjects.find(decl->id); stack != model_.stackObjects.end()) {
            value = emitStackObject(decl, stack->second);
        }
        else if (decl->initializer != nullptr) {
            value = emitOwnedAs(decl->initializer, local->type);
        }
        else if (auto object = model_.defaultObjects.find(decl->id); object != model_.defaultObjects.end()) {
            value = builder_.CreateCall(newFunctions_.at(object->second), {}, decl->name);
        }
        else {
            value = defaultValue(local->type);
        }
        // Each pass of a loop declares a new variable, so closures made in
        // different passes don't share it.
        if (isBoxed(local) && !loops_.empty()) {
            allocateBox(local);
        }
        storeLocal(local, value);
        break;
    }
    case NodeKind::assignment: {
        auto assignment = static_cast<const Assignment*>(statement);
        if (sema::isDiscard(assignment)) {
            emitAs(assignment->value, model_.typeOf(assignment->value));
            break;
        }
        const sema::LocalInfo* local = model_.localOf(assignment->target);
        if (emitStringAppend(assignment)) {
            break;
        }
        if (local != nullptr) {
            auto stack = model_.stackObjects.find(assignment->id);
            llvm::Value* value = stack != model_.stackObjects.end() ? emitStackObject(assignment, stack->second)
                                                                    : emitOwnedAs(assignment->value, local->type);
            if (isBoxed(local) && !loops_.empty() && model_.implicitDeclarations.count(assignment->id) != 0) {
                allocateBox(local);
            }
            storeLocal(local, value);
        }
        else {
            const Type* type = model_.typeOf(assignment->target);
            llvm::Value* value = emitOwnedAs(assignment->value, type);
            const sema::FieldInfo* field = assignedField(assignment->target);
            if (field != nullptr && field->bitWidth != 0) {
                // Read the unit, replace the field's bits, write it back.
                llvm::Align align;
                bool isVolatile = placeAccess(assignment->target, align);
                llvm::Value* address = emitAddress(assignment->target);
                llvm::Value* unit = builder_.CreateAlignedLoad(llvmType(type), address, align, isVolatile);
                builder_.CreateAlignedStore(insertBits(unit, field, value), address, align, isVolatile);
            }
            else if (throughPointer(assignment->target)) {
                // Through a pointer: plain data, so no ARC; volatile when the pointer is.
                llvm::Align align;
                bool isVolatile = placeAccess(assignment->target, align);
                builder_.CreateAlignedStore(value, emitAddress(assignment->target), align, isVolatile);
            }
            else if (field != nullptr && field->isAtomic) {
                atomicStore(value, emitAddress(assignment->target));
            }
            else {
                storeHeld(emitAddress(assignment->target), value, type, field != nullptr ? field->ownership : sema::Ownership::strong);
            }
        }
        break;
    }
    case NodeKind::expressionStmt: {
        const Node* expression = static_cast<const ExpressionStmt*>(statement)->expression;
        emitAs(expression, model_.typeOf(expression));
        break;
    }
    case NodeKind::returnStmt: {
        auto ret = static_cast<const ReturnStmt*>(statement);
        if (!inlinedExits_.empty()) {
            const Type* result = inlinedExits_.back().result;
            llvm::Value* owned = nullptr;
            if (!ret->values.empty() && inlinedExits_.back().slot != nullptr) {
                owned = emitOwnedAs(ret->values[0], result);
            }
            else if (!ret->values.empty()) {
                // A value the send doesn't use (`Clock nanosecondsToRun:`) is still worked out.
                emitAs(ret->values[0], model_.typeOf(ret->values[0]));
            }
            emitInlinedLeave(owned);
            break;
        }
        if (forDoBlock_ != nullptr) {
            emitLeave(ret->values.empty() ? nullptr : emitOwnedAs(ret->values[0], forDoBlock_->result->type));
            break;
        }
        const Type* resultType = block_ != nullptr ? block_->type->result : message_->returnType;
        emitReturn(ret->values.empty() ? nullptr : emitOwnedAs(ret->values[0], resultType));
        break;
    }
    case NodeKind::failStmt:
        emitFail(static_cast<const FailStmt*>(statement));
        break;
    case NodeKind::deferStmt:
        scopes_.back().defers.push_back(static_cast<const DeferStmt*>(statement));
        break;
    case NodeKind::ifStmt:
        emitIf(static_cast<const IfStmt*>(statement));
        break;
    case NodeKind::whileStmt: {
        auto loop = static_cast<const WhileStmt*>(statement);
        llvm::BasicBlock* condition = llvm::BasicBlock::Create(context_, "while.cond", function_);
        llvm::BasicBlock* body = llvm::BasicBlock::Create(context_, "while.body", function_);
        llvm::BasicBlock* exit = llvm::BasicBlock::Create(context_, "while.end", function_);
        builder_.CreateBr(condition);
        builder_.SetInsertPoint(condition);
        llvm::Value* test = emitAs(loop->condition, model_.types.boolType());
        flushTemporaries(mark);
        builder_.CreateCondBr(test, body, exit);
        builder_.SetInsertPoint(body);
        pushLoop(exit, condition);
        emitGroup(loop->body);
        loops_.pop_back();
        if (!blockTerminated()) {
            builder_.CreateBr(condition);
        }
        builder_.SetInsertPoint(exit);
        break;
    }
    case NodeKind::loopStmt: {
        auto loop = static_cast<const LoopStmt*>(statement);
        llvm::BasicBlock* body = llvm::BasicBlock::Create(context_, "loop.body", function_);
        llvm::BasicBlock* exit = llvm::BasicBlock::Create(context_, "loop.end", function_);
        builder_.CreateBr(body);
        builder_.SetInsertPoint(body);
        pushLoop(exit, body);
        emitGroup(loop->body);
        loops_.pop_back();
        if (!blockTerminated()) {
            builder_.CreateBr(body);
        }
        builder_.SetInsertPoint(exit);
        break;
    }
    case NodeKind::forStmt:
        openScope(statement);
        emitFor(static_cast<const ForStmt*>(statement));
        locateEnd(statement);
        closeScope();
        break;
    case NodeKind::destructuring:
        emitDestructuring(static_cast<const Destructuring*>(statement));
        break;
    case NodeKind::breakStmt:
        leaveScopes(loops_.back().scopes, nullptr);
        builder_.CreateBr(loops_.back().breakTarget);
        break;
    case NodeKind::continueStmt:
        leaveScopes(loops_.back().scopes, nullptr);
        builder_.CreateBr(loops_.back().continueTarget);
        break;
    case NodeKind::caseStmt:
        emitCase(static_cast<const CaseStmt*>(statement));
        break;
    case NodeKind::statementGroup:
        // A @[compiletime] block already ran during compilation.
        if (model_.compileTimeNodes.count(statement->id) == 0) {
            emitGroup(statement);
        }
        break;
    default:
        break;
    }
    flushTemporaries(mark);
}

// What's left to run of a condition that was decided when compiling: `f` in `f and false`.
void Generator::emitDecided(const Node* condition, const sema::SemanticModel::DecidedCondition& decided)
{
    if (!decided.isConstant) {
        size_t mark = temporaries_.size();
        emitAs(condition, model_.types.boolType());
        flushTemporaries(mark);
    }
}

void Generator::emitIf(const IfStmt* statement)
{
    if (const auto* decided = model_.decidedCondition(statement->condition)) {
        emitDecided(statement->condition, *decided);
        const Node* body = decided->value ? statement->thenBody : statement->elseBody;
        if (body != nullptr && body->kind == NodeKind::ifStmt) {
            locate(body);
            emitIf(static_cast<const IfStmt*>(body));
        }
        else if (body != nullptr) {
            emitGroup(body);
        }
        return;
    }
    llvm::BasicBlock* thenBlock = llvm::BasicBlock::Create(context_, "if.then", function_);
    llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "if.end", function_);
    llvm::BasicBlock* elseBlock = statement->elseBody != nullptr ? llvm::BasicBlock::Create(context_, "if.else", function_) : merge;
    size_t mark = temporaries_.size();
    llvm::Value* test = emitAs(statement->condition, model_.types.boolType());
    flushTemporaries(mark);
    builder_.CreateCondBr(test, thenBlock, elseBlock);

    // The jump past an arm belongs to its closing brace: on the `if` line, stepping would go back there.
    builder_.SetInsertPoint(thenBlock);
    emitGroup(statement->thenBody);
    locateEnd(statement->thenBody);
    if (!blockTerminated()) {
        builder_.CreateBr(merge);
    }
    if (statement->elseBody != nullptr) {
        builder_.SetInsertPoint(elseBlock);
        locate(statement->elseBody);
        if (statement->elseBody->kind == NodeKind::ifStmt) {
            emitIf(static_cast<const IfStmt*>(statement->elseBody));
        }
        else {
            emitGroup(statement->elseBody);
        }
        locateEnd(statement->elseBody);
        if (!blockTerminated()) {
            builder_.CreateBr(merge);
        }
    }
    builder_.SetInsertPoint(merge);
}

void Generator::emitFor(const ForStmt* statement)
{
    if (auto forDo = model_.forDoLoops.find(statement->id); forDo != model_.forDoLoops.end()) {
        emitForDo(forDo->second);
        return;
    }
    const sema::LocalInfo* local = model_.localOf(statement);
    const auto& statements = static_cast<const StatementGroup*>(statement->body)->statements;
    if (const sema::SendInfo* each = model_.sendOf(statement); each != nullptr && each->kind == SendKind::collectionRange) {
        loopPattern_ = statement->pattern.empty() ? nullptr : statement;
        emitCollectionLoop(statement->iterable, each->operandType, {local}, statements, "for");
        return;
    }
    if (const sema::SendInfo* range = model_.sendOf(statement->iterable); range != nullptr && range->kind == SendKind::enumRange) {
        const Type* element = sema::canonical(range->operandType);
        if (auto interval = nodeCast<KeywordSend>(statement->iterable)) {
            const sema::EnumInfo* info = sema::decay(element)->enumInfo;
            llvm::Value* low = enumOrdinal(emitAs(interval->receiver, element), info);
            llvm::Value* high = enumOrdinal(emitAs(interval->arguments[0], element), info);
            emitOrdinalLoop(local, element, low, high, statements, nullptr);
        }
        else {
            bool isEnumType = sema::isEnum(element);
            int64_t low = isEnumType ? 0 : element->low;
            int64_t high = isEnumType ? static_cast<int64_t>(element->enumInfo->members.size()) - 1 : element->high;
            emitOrdinalLoop(local, element, builder_.getInt64(static_cast<uint64_t>(low)), builder_.getInt64(static_cast<uint64_t>(high)), statements, nullptr);
        }
        return;
    }
    auto interval = static_cast<const KeywordSend*>(statement->iterable);
    auto body = static_cast<const StatementGroup*>(statement->body);
    emitCountingLoop(model_.localOf(statement), interval->receiver, interval->arguments[0], body->statements);
}

// `for x in obj` through obj's `do:` (D19): send `do:` with the body's block, then act on
// how the loop stopped. The state is 0 while running; the body sets 1 on `break` and 2
// on `return`; 3 marks the loop ended, so a `do:` that runs the block later traps.
void Generator::emitForDo(const sema::ForDoInfo* forDo)
{
    storeLocal(forDo->subject, emitOwnedAs(forDo->loop->iterable, forDo->subject->type));
    store(forDo->state, builder_.getInt32(0));
    size_t mark = temporaries_.size();
    emitAs(forDo->send, model_.typeOf(forDo->send));
    flushTemporaries(mark);
    if (blockTerminated()) {
        return;
    }
    llvm::Value* state = builder_.CreateLoad(builder_.getInt32Ty(), addressOf(forDo->state), "for.state");
    store(forDo->state, builder_.getInt32(3));
    if (!forDo->returns) {
        return;
    }
    llvm::BasicBlock* leave = llvm::BasicBlock::Create(context_, "for.return", function_);
    llvm::BasicBlock* after = llvm::BasicBlock::Create(context_, "for.after", function_);
    builder_.CreateCondBr(builder_.CreateICmpEQ(state, builder_.getInt32(2)), leave, after);
    builder_.SetInsertPoint(leave);
    llvm::Value* owned = nullptr;
    const Type* result = forDo->result->type;
    if (sema::isValueType(result) && result->kind != TypeKind::voidType) {
        // Moved out of the variable, so leaving its scope doesn't release it.
        llvm::Value* address = addressOf(forDo->result);
        owned = builder_.CreateLoad(llvmType(result), address, "for.result");
        builder_.CreateStore(llvm::Constant::getNullValue(llvmType(result)), address);
    }
    if (!inlinedExits_.empty()) {
        emitInlinedLeave(owned);
    }
    else {
        emitLeave(owned);
    }
    builder_.SetInsertPoint(after);
}

void Generator::emitLeave(llvm::Value* owned)
{
    if (forDoBlock_ == nullptr) {
        emitReturn(owned);
        return;
    }
    if (owned != nullptr) {
        builder_.CreateStore(owned, addressOf(forDoBlock_->result));
    }
    store(forDoBlock_->state, builder_.getInt32(2));
    emitReturn(builder_.getFalse());
}

// The block of a for-do loop: trap if `do:` runs it after the loop stopped; `continue`
// and the end answer true, `break` answers false.
void Generator::emitForDoBody(const sema::BlockInfo* info)
{
    const sema::ForDoInfo* forDo = forDoBlock_;
    llvm::Value* state = builder_.CreateLoad(builder_.getInt32Ty(), addressOf(forDo->state), "for.state");
    // Only the trap has the header's line: the test runs on every pass.
    trapIf(builder_.CreateICmpNE(state, builder_.getInt32(0)), abi::TrapReason::loopBodyAfterStop, info->node);
    llvm::BasicBlock* broke = llvm::BasicBlock::Create(context_, "for.break", function_);
    llvm::BasicBlock* next = llvm::BasicBlock::Create(context_, "for.next", function_);
    pushLoop(broke, next);
    emitStatements(info->node->statements);
    loops_.pop_back();
    locateEnd(info->node);
    if (!blockTerminated()) {
        builder_.CreateBr(next);
    }
    builder_.SetInsertPoint(next);
    emitReturn(builder_.getTrue());
    builder_.SetInsertPoint(broke);
    store(forDo->state, builder_.getInt32(1));
    emitReturn(builder_.getFalse());
}

// Visits low..high inclusive (`for i in a to: b`, `a to: b do: { [i] }`). The
// exit test happens before the increment, so `high` may be the type's maximum.
void Generator::emitCountingLoop(const sema::LocalInfo* local, const Node* lowNode, const Node* highNode, const std::vector<Node*>& statements)
{
    const Type* type = local->type;
    llvm::Value* low = emitAs(lowNode, type);
    llvm::Value* high = emitAs(highNode, type);

    llvm::BasicBlock* body = llvm::BasicBlock::Create(context_, "for.body", function_);
    llvm::BasicBlock* step = llvm::BasicBlock::Create(context_, "for.step", function_);
    llvm::BasicBlock* increment = llvm::BasicBlock::Create(context_, "for.inc", function_);
    llvm::BasicBlock* exit = llvm::BasicBlock::Create(context_, "for.end", function_);
    store(local, low);
    llvm::Value* nonEmpty = type->isSigned ? builder_.CreateICmpSLE(low, high) : builder_.CreateICmpULE(low, high);
    builder_.CreateCondBr(nonEmpty, body, exit);
    placeHere({step, increment});

    builder_.SetInsertPoint(body);
    pushLoop(exit, step);
    emitLoopBody(statements);
    loops_.pop_back();
    leaveBody(step, statements);

    builder_.SetInsertPoint(step);
    llvm::Value* current = builder_.CreateLoad(llvmType(type), addressOf(local));
    builder_.CreateCondBr(builder_.CreateICmpEQ(current, high), exit, increment);
    builder_.SetInsertPoint(increment);
    store(local, builder_.CreateAdd(current, llvm::ConstantInt::get(llvmType(type), 1)));
    builder_.CreateBr(body);

    builder_.SetInsertPoint(exit);
}

// One error of several types: the class of its payload is only there when the tag says so.
llvm::Value* Generator::errorSupports(llvm::Value* tagMatches, llvm::StructType* layout, llvm::Value* slot, const sema::ClassInfo* wanted)
{
    llvm::BasicBlock* from = builder_.GetInsertBlock();
    llvm::BasicBlock* test = llvm::BasicBlock::Create(context_, "case.class", function_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(context_, "case.tested", function_);
    builder_.CreateCondBr(tagMatches, test, done);
    builder_.SetInsertPoint(test);
    llvm::Value* object = builder_.CreateLoad(builder_.getPtrTy(), builder_.CreateStructGEP(layout, slot, 1), "error");
    llvm::Value* supports = classSupports(builder_.CreateLoad(builder_.getPtrTy(), object, "isa"), wanted);
    llvm::BasicBlock* tested = builder_.GetInsertBlock();
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    llvm::PHINode* result = builder_.CreatePHI(builder_.getInt1Ty(), 2, "case.matches");
    result->addIncoming(builder_.getFalse(), from);
    result->addIncoming(supports, tested);
    return result;
}

void Generator::emitCase(const CaseStmt* statement)
{
    if (auto decided = model_.decidedCases.find(statement->id); decided != model_.decidedCases.end()) {
        size_t mark = temporaries_.size();
        if (decided->second != nullptr) {
            emitCaseBody(statement, static_cast<const BlockLiteral*>(decided->second->body)->statements);
        }
        else if (caseValue_ != nullptr && caseValue_->statement == statement) {
            emitCaseValue(statement->elseBody);
        }
        else {
            emitGroup(statement->elseBody);
        }
        flushTemporaries(mark);
        return;
    }
    const Type* type = model_.typeOf(statement->subject);
    // Entries that name types, over an error that can only have one: nothing to test.
    const bool singleError = model_.singleErrorCases.count(statement->id) != 0;
    llvm::Value* subject = emitAs(statement->subject, type);
    // What an entry can bind; a payload enum's payload is loaded for the entry instead.
    llvm::Value* whole = subject;
    llvm::Value* isa = nullptr;
    if (singleError) {
        subject = builder_.getInt8(0);
    }
    else if (sema::isClass(type)) {
        isa = builder_.CreateLoad(builder_.getPtrTy(), subject, "isa");
    }
    bool isSigned = !singleError && type->isSigned;
    // A payload enum is matched on its tag; the payload is read from a copy when an entry binds it.
    llvm::StructType* payloadLayout = nullptr;
    llvm::Value* payloadSlot = nullptr;
    if (!singleError && sema::isPayloadEnum(sema::canonical(type))) {
        payloadLayout = llvm::cast<llvm::StructType>(subject->getType());
        payloadSlot = spill(subject, "case.subject");
        subject = builder_.CreateExtractValue(subject, {0});
        isSigned = false;
    }
    llvm::Type* llvmSubject = subject->getType();
    llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "case.end", function_);

    for (const Node* node : statement->entries) {
        auto entry = nodeCast<CaseEntry>(node);
        auto ranges = model_.caseRanges.find(entry->id);
        llvm::Value* matches = builder_.getFalse();
        for (const sema::CaseRange& range : ranges->second) {
            if (isa != nullptr) {
                llvm::Value* test = range.classInfo != nullptr ? classSupports(isa, range.classInfo) : builder_.getTrue();
                matches = builder_.CreateOr(matches, test);
                continue;
            }
            llvm::Value* low = llvm::ConstantInt::get(llvmSubject, range.low, isSigned);
            llvm::Value* high = llvm::ConstantInt::get(llvmSubject, range.high, isSigned);
            llvm::Value* test = nullptr;
            if (range.low == range.high) {
                test = builder_.CreateICmpEQ(subject, low);
                if (range.classInfo != nullptr) {
                    test = errorSupports(test, payloadLayout, payloadSlot, range.classInfo);
                }
            }
            else if (isSigned) {
                test = builder_.CreateAnd(builder_.CreateICmpSGE(subject, low), builder_.CreateICmpSLE(subject, high));
            }
            else {
                test = builder_.CreateAnd(builder_.CreateICmpUGE(subject, low), builder_.CreateICmpULE(subject, high));
            }
            matches = builder_.CreateOr(matches, test);
        }
        llvm::BasicBlock* bodyBlock = llvm::BasicBlock::Create(context_, "case.entry", function_);
        llvm::BasicBlock* next = llvm::BasicBlock::Create(context_, "case.next", function_);
        builder_.CreateCondBr(matches, bodyBlock, next);
        builder_.SetInsertPoint(bodyBlock);
        auto body = static_cast<const BlockLiteral*>(entry->body);
        const sema::BlockInfo* block = model_.blockOf(body);
        for (const sema::LocalInfo* bound : block != nullptr ? block->params : std::vector<sema::LocalInfo*>{}) {
            llvm::Value* value = payloadSlot != nullptr && !singleError
                                     ? builder_.CreateLoad(llvmType(bound->type), builder_.CreateStructGEP(payloadLayout, payloadSlot, 1))
                                     : whole;
            if (!isStackOnly(bound)) {
                retainValue(value, bound->type);
            }
            storeLocal(bound, value);
        }
        size_t mark = temporaries_.size();
        emitCaseBody(statement, body->statements);
        flushTemporaries(mark);
        KeepLocation keep(builder_);
        locateEnd(body);
        if (!blockTerminated()) {
            builder_.CreateBr(merge);
        }
        builder_.SetInsertPoint(next);
    }
    if (statement->elseBody != nullptr && caseValue_ != nullptr && caseValue_->statement == statement) {
        emitCaseValue(statement->elseBody);
    }
    else if (statement->elseBody != nullptr) {
        emitGroup(statement->elseBody);
    }
    else if (model_.exhaustiveCases.count(statement->id) != 0) {
        // Every value is covered, so control can't get here.
        builder_.CreateUnreachable();
    }
    if (!blockTerminated()) {
        KeepLocation keep(builder_);
        locateEnd(statement);
        builder_.CreateBr(merge);
    }
    builder_.SetInsertPoint(merge);
}

// ---------------------------------------------------------------------------
// expressions

// A borrowed use: an owned reference result becomes a temporary, released when
// the statement ends.
llvm::Value* Generator::emitAs(const Node* expression, const Type* target)
{
    llvm::Value* value = emit(expression);
    if (value != nullptr && sema::needsCleanup(model_.typeOf(expression)) && producesOwned(expression)) {
        addTemporary(value, model_.typeOf(expression));
    }
    return convertValue(expression, value, target);
}

// `expression`'s value as `target`: widen, except that into an integer subrange the
// value provably fits (sema/ranges.h) it goes unchecked.
llvm::Value* Generator::convertValue(const Node* expression, llvm::Value* value, const Type* target)
{
    const Type* from = sema::canonical(model_.typeOf(expression));
    const Type* to = sema::canonical(target);
    if (value != nullptr && to != nullptr && from != to && sema::isSubrange(to) && sema::isInteger(to->inner) &&
        sema::isInteger(sema::decay(from))) {
        std::optional<sema::IntegerRange> range = sema::integerRange(expression, model_);
        if (range && range->within(to->low, to->high)) {
            return narrowToSubrange(value, from, to, false);
        }
    }
    return widen(value, model_.typeOf(expression), target);
}

llvm::Value* Generator::widen(llvm::Value* value, const Type* from, const Type* to)
{
    from = sema::canonical(from);
    to = sema::canonical(to);
    if (from == to || to == nullptr || from == nullptr || value == nullptr) {
        return value;
    }
    if (sema::isOptional(to) || sema::isSubrange(to) || sema::isSubrange(from) || from->distinctOf != nullptr) {
        return coerce(value, from, to);
    }
    if (sema::isInteger(from) && sema::isInteger(to)) {
        return from->isSigned ? builder_.CreateSExt(value, llvmType(to)) : builder_.CreateZExt(value, llvmType(to));
    }
    if (sema::isReal(from) && sema::isReal(to)) {
        return builder_.CreateFPExt(value, llvmType(to));
    }
    // A real next to a vector goes to every lane.
    if (sema::isVector(to) && !sema::isVector(from)) {
        llvm::Value* lane = widen(value, from, to->inner);
        return builder_.CreateVectorSplat(static_cast<unsigned>(to->count), lane);
    }
    return value;
}

// A bit-field's value from its storage unit: shifted to the top, then back down, which
// sign-extends a signed field and zero-extends an unsigned one.
llvm::Value* Generator::extractBits(llvm::Value* unit, const sema::FieldInfo* field)
{
    unsigned total = unit->getType()->getIntegerBitWidth();
    llvm::Value* top = builder_.CreateShl(unit, total - field->bitOffset - field->bitWidth);
    llvm::Value* shift = llvm::ConstantInt::get(unit->getType(), total - field->bitWidth);
    return sema::canonical(field->type)->isSigned ? builder_.CreateAShr(top, shift, field->name) : builder_.CreateLShr(top, shift, field->name);
}

// The unit with the field's bits replaced by `value`, which must fit (trap integerOverflow).
llvm::Value* Generator::insertBits(llvm::Value* unit, const sema::FieldInfo* field, llvm::Value* value)
{
    llvm::Type* type = unit->getType();
    unsigned total = type->getIntegerBitWidth();
    if (field->bitWidth < total) {
        llvm::Value* shift = llvm::ConstantInt::get(type, total - field->bitWidth);
        llvm::Value* top = builder_.CreateShl(value, shift);
        llvm::Value* back = sema::canonical(field->type)->isSigned ? builder_.CreateAShr(top, shift) : builder_.CreateLShr(top, shift);
        trapIf(builder_.CreateICmpNE(back, value), abi::TrapReason::integerOverflow);
    }
    llvm::APInt mask = llvm::APInt::getBitsSet(total, field->bitOffset, field->bitOffset + field->bitWidth);
    llvm::Value* cleared = builder_.CreateAnd(unit, llvm::ConstantInt::get(type, ~mask));
    llvm::Value* placed = builder_.CreateAnd(builder_.CreateShl(value, field->bitOffset), llvm::ConstantInt::get(type, mask));
    return builder_.CreateOr(cleared, placed);
}

llvm::Value* Generator::emitAddress(const Node* expression)
{
    if (auto held = heldReceivers_.find(expression); held != heldReceivers_.end() && held->second.address != nullptr) {
        return held->second.address;
    }
    if (auto field = model_.selfFieldRefs.find(expression->id); field != model_.selfFieldRefs.end() && field->second->threadLocal != nullptr) {
        return threadLocalAddress(field->second->threadLocal);
    }
    if (expression->kind == NodeKind::selfExpr) {
        const sema::LocalInfo* self = model_.localOf(expression);
        return self != nullptr && !sema::isClass(self->type) ? addressOf(self) : nullptr;
    }
    if (expression->kind == NodeKind::identifier) {
        auto field = model_.selfFieldRefs.find(expression->id);
        if (field != model_.selfFieldRefs.end() && field->second->owner == nullptr) {
            // A record extension's self is the record value in its slot.
            const sema::RecordInfo* record = message_->self->type->record;
            return builder_.CreateStructGEP(structType(record), addressOf(message_->self), recordSlot(record, field->second->index),
                                            field->second->name);
        }
        if (field != model_.selfFieldRefs.end()) {
            return fieldAddress(selfValue(), field->second);
        }
        const sema::LocalInfo* local = model_.localOf(expression);
        if (local == nullptr) {
            return nullptr;
        }
        // A narrowed optional of a value: its value is the payload, after the flag.
        if (model_.narrowedReads.count(expression->id) != 0 && !sema::isWordOptional(local->type)) {
            return builder_.CreateStructGEP(llvmType(local->type), addressOf(local), 1, local->name);
        }
        return addressOf(local);
    }
    if (auto access = nodeCast<FieldAccess>(expression)) {
        if (sema::isClass(model_.typeOf(access->receiver))) {
            return fieldAddress(emitAs(access->receiver, nullptr), model_.fieldOf(access));
        }
        if (const Type* pointer = sema::canonical(model_.typeOf(access->receiver)); sema::isPointer(pointer)) {
            return builder_.CreateStructGEP(structType(pointer->inner->record), emitAs(access->receiver, nullptr),
                                            recordSlot(pointer->inner->record, model_.fieldOf(access)->index), access->field);
        }
        llvm::Value* base = emitAddress(access->receiver);
        if (base == nullptr) {
            return nullptr;
        }
        const Type* recordType = model_.typeOf(access->receiver);
        return builder_.CreateStructGEP(structType(recordType->record), base, recordSlot(recordType->record, model_.fieldOf(access)->index), access->field);
    }
    // `(a at: i).x := …`: an element of a fixed array that has an address of its own.
    if (auto keyword = nodeCast<KeywordSend>(expression)) {
        const sema::SendInfo* send = model_.sendOf(keyword);
        const Type* type = sema::canonical(model_.typeOf(keyword->receiver));
        if (send != nullptr && send->kind == SendKind::containerAt && type->kind == TypeKind::fixedArray) {
            llvm::Value* base = emitAddress(keyword->receiver);
            if (base == nullptr) {
                return nullptr;
            }
            llvm::Value* index = fixedIndex(emitAs(keyword->arguments[0], type->key), type);
            return builder_.CreateInBoundsGEP(llvmType(type), base, {builder_.getInt64(0), index});
        }
    }
    return nullptr;
}

llvm::Value* Generator::emitLiteral(const Node* node)
{
    const Type* type = model_.typeOf(node);
    if (auto integer = nodeCast<IntegerLiteral>(node)) {
        if (sema::isReal(type)) {
            double value = static_cast<double>(integer->value);
            return llvm::ConstantFP::get(llvmType(type), integer->negative ? -value : value);
        }
        uint64_t bits = integer->negative ? (~integer->value + 1) : integer->value;
        return llvm::ConstantInt::get(llvmType(type), bits, type->isSigned);
    }
    if (auto real = nodeCast<RealLiteral>(node)) {
        return llvm::ConstantFP::get(llvmType(type), real->value);
    }
    if (auto character = nodeCast<CharLiteral>(node)) {
        return builder_.getInt32(character->codepoint);
    }
    if (auto string = nodeCast<StringLiteral>(node)) {
        return stringLiteral(string->value);
    }
    return builder_.getInt1(static_cast<const BoolLiteral*>(node)->value);
}

// A constant written as a bare literal takes the type its use gives it, as the literal
// would (sema checked the value fits); others are their own type.
llvm::Value* Generator::constantValue(const Node* use, const sema::ConstantInfo* constant)
{
    const Type* wanted = sema::canonical(model_.typeOf(use));
    const Type* own = sema::canonical(constant->type);
    const sema::ConstValue* value = constant->item != nullptr ? constant->item->value : nullptr;
    if (wanted == nullptr || wanted == own || wanted->kind == TypeKind::error) {
        return materialize(value, constant->type);
    }
    // Not evaluated yet (compile-time code is being compiled): a placeholder of the use's type.
    if (value == nullptr) {
        return materialize(nullptr, wanted);
    }
    if (sema::isInteger(own) && sema::isReal(wanted)) {
        int64_t number = own->isSigned ? static_cast<int64_t>(value->bits << (64 - own->bits)) >> (64 - own->bits) : static_cast<int64_t>(value->bits);
        double real = own->isSigned ? static_cast<double>(number) : static_cast<double>(value->bits);
        return llvm::ConstantFP::get(llvmType(wanted), real);
    }
    return materialize(value, wanted);
}

llvm::Value* Generator::emit(const Node* expression)
{
    if (auto held = heldReceivers_.find(expression); held != heldReceivers_.end() && held->second.value != nullptr) {
        return held->second.value;
    }
    else if (held != heldReceivers_.end() && held->second.address != nullptr) {
        return builder_.CreateLoad(llvmType(held->second.type), held->second.address);
    }
    if (auto named = model_.classValues.find(expression->id); named != model_.classValues.end()) {
        const sema::LocalInfo* self = model_.localOf(expression);
        return self != nullptr ? static_cast<llvm::Value*>(builder_.CreateLoad(builder_.getPtrTy(), addressOf(self), "self")) : classGlobals_.at(named->second);
    }
    switch (expression->kind) {
    case NodeKind::integerLiteral:
    case NodeKind::realLiteral:
    case NodeKind::boolLiteral:
    case NodeKind::charLiteral:
    case NodeKind::stringLiteral:
        return emitLiteral(expression);
    case NodeKind::interpolatedString:
        return emitInterpolatedString(static_cast<const InterpolatedString*>(expression));
    case NodeKind::arrayLiteral:
    case NodeKind::tupleLiteral: {
        const sema::SendInfo* send = model_.sendOf(expression);
        return send != nullptr ? emitSend(expression, *send) : nullptr;
    }
    case NodeKind::identifier:
    case NodeKind::selfExpr: {
        const Type* type = model_.typeOf(expression);
        if (auto constant = model_.constantRefs.find(expression->id); constant != model_.constantRefs.end()) {
            return constantValue(expression, constant->second);
        }
        llvm::Value* value = nullptr;
        if (auto field = model_.selfFieldRefs.find(expression->id); field != model_.selfFieldRefs.end()) {
            if (field->second->ownership != sema::Ownership::strong) {
                return loadHeld(emitAddress(expression), type, field->second->ownership, field->second->name);
            }
            if (field->second->isAtomic) {
                return atomicLoad(emitAddress(expression), type);
            }
            value = builder_.CreateLoad(llvmType(type), emitAddress(expression));
            if (field->second->bitWidth != 0) {
                return extractBits(value, field->second);
            }
        }
        else {
            const sema::LocalInfo* local = model_.localOf(expression);
            if (local == nullptr || !sema::isValueType(local->type)) {
                return nullptr;
            }
            if (local->ownership != sema::Ownership::strong) {
                return loadHeld(addressOf(local), local->type, local->ownership, local->name);
            }
            value = builder_.CreateLoad(llvmType(local->type), addressOf(local), local->name);
            if (model_.narrowedReads.count(expression->id) != 0) {
                value = optionalValue(value, local->type);
            }
        }
        // Loads that something else could overwrite mid-statement (fields, captured
        // variables) are retained so the value stays alive while it's used.
        if (producesOwned(expression)) {
            retainValue(value, type);
        }
        return value;
    }
    case NodeKind::superExpr:   // the object of a field's accessor, `super name`
        return selfValue();
    case NodeKind::nilLiteral:
        return llvm::ConstantPointerNull::get(builder_.getPtrTy());
    case NodeKind::blockLiteral:
        return emitBlockLiteral(static_cast<const BlockLiteral*>(expression));
    case NodeKind::ifExpr:
        return emitIfExpression(static_cast<const IfExpr*>(expression));
    case NodeKind::caseExpr:
        return emitCaseExpression(static_cast<const CaseExpr*>(expression));
    case NodeKind::fieldAccess: {
        auto access = static_cast<const FieldAccess*>(expression);
        if (auto constant = model_.constantRefs.find(access->id); constant != model_.constantRefs.end()) {
            return constantValue(expression, constant->second);
        }
        const Type* type = model_.typeOf(access);
        if (model_.selfFieldRefs.count(access->id) != 0) {   // `space.name` of a @[threadLocal] variable
            llvm::Value* value = builder_.CreateLoad(llvmType(type), emitAddress(access), access->field);
            if (sema::needsCleanup(type)) {
                retainValue(value, type);
            }
            return value;
        }
        if (llvm::Value* address = emitAddress(access)) {
            const sema::FieldInfo* field = model_.fieldOf(access);
            if (field != nullptr && field->ownership != sema::Ownership::strong) {
                return loadHeld(address, type, field->ownership, access->field);
            }
            if (field != nullptr && field->isAtomic) {
                return atomicLoad(address, type);
            }
            llvm::Align align;
            bool isVolatile = placeAccess(access, align);
            llvm::Value* value = builder_.CreateAlignedLoad(llvmType(type), address, align, isVolatile, access->field);
            if (field != nullptr && field->bitWidth != 0) {
                return extractBits(value, field);
            }
            if (producesOwned(access)) {
                retainValue(value, type);
            }
            return value;
        }
        const sema::RecordInfo* record = sema::canonical(model_.typeOf(access->receiver))->record;
        if (record->isUnion) {
            llvm::Value* spill = entryAlloca(structType(record), "union");
            builder_.CreateStore(emit(access->receiver), spill);
            return builder_.CreateLoad(llvmType(model_.fieldOf(access)->type), spill, access->field);
        }
        const sema::FieldInfo* field = model_.fieldOf(access);
        if (record->isTuple) {
            // An element of a tuple value (a result, say): the tuple lives to the statement's end, the element is retained.
            llvm::Value* tuple = emitAs(access->receiver, model_.typeOf(access->receiver));
            llvm::Value* element = builder_.CreateExtractValue(tuple, {recordSlot(record, field->index)}, access->field);
            retainValue(element, field->type);
            return element;
        }
        llvm::Value* member = builder_.CreateExtractValue(emit(access->receiver), {recordSlot(record, field->index)}, access->field);
        return field->bitWidth != 0 ? extractBits(member, field) : member;
    }
    case NodeKind::attributedExpr:
        if (auto item = model_.compileTimeNodes.find(expression->id); item != model_.compileTimeNodes.end()) {
            return materialize(item->second->value, item->second->type);
        }
        return emit(static_cast<const AttributedExpr*>(expression)->expression);
    case NodeKind::unarySend:
    case NodeKind::binarySend:
    case NodeKind::keywordSend: {
        const sema::SendInfo* send = model_.sendOf(expression);
        if (send == nullptr) {
            return nullptr;
        }
        size_t mark = temporaries_.size();
        llvm::Value* value = send->answers != nullptr ? emitAnsweringSend(expression, *send) : emitSendOrFail(expression, *send);
        releaseContainersOf(expression, mark);
        return value;
    }
    default:
        return nullptr;
    }
}

llvm::Value* Generator::emitSendOrFail(const Node* node, const sema::SendInfo& send)
{
    const sema::Failure* failure = model_.failureOf(node);
    if (failure != nullptr && send.target != nullptr && send.target->slotFailureType != nullptr) {
        return emitFailingSend(node, send, *failure);
    }
    return emitSend(node, send);
}

llvm::Value* Generator::emitAnsweringSend(const Node* node, const sema::SendInfo& send)
{
    const Node* receiver = sema::sendReceiver(node);
    HeldReceiver held;
    held.type = model_.typeOf(receiver);
    if (held.type->kind == TypeKind::meta) {
        held.value = receivingClass(receiver, send);
        held.type = send.answers;
    }
    else if (send.kind == SendKind::superCall) {
        held.value = selfValue();
        held.type = send.answers;
    }
    else if (!sema::changesReceiver(send)) {   // one that does opens the place itself (openPlace)
        held.value = emit(receiver);
        // An inlined loop's body may assign the variable, so the loop's receiver is kept too.
        bool loops = send.kind == SendKind::inlineDo || send.kind == SendKind::inlineEnumDo;
        if (producesOwned(receiver)) {
            addTemporary(held.value, held.type);
        }
        else if (loops && sema::needsCleanup(held.type)) {
            retainValue(held.value, held.type);
            addTemporary(held.value, held.type);
        }
    }
    heldReceivers_[receiver] = held;
    llvm::Value* value = emitSendOrFail(node, send);
    // A send that can fail has answered already, on the path where it succeeded.
    if (!heldReceivers_.at(receiver).answered) {
        ensureLiveBlock();
        value = answerReceiver(node);
    }
    heldReceivers_.erase(receiver);
    return value;
}

llvm::Value* Generator::answerReceiver(const Node* node)
{
    HeldReceiver& held = heldReceivers_.at(sema::sendReceiver(node));
    held.answered = true;
    llvm::Value* value = held.address != nullptr ? builder_.CreateLoad(llvmType(held.type), held.address, "answer") : held.value;
    retainValue(value, held.type);
    return value;
}

llvm::Value* Generator::emitSend(const Node* node, const sema::SendInfo& send)
{
    const Type* type = send.operandType;
    switch (send.kind) {
    case SendKind::arithmetic:
    case SendKind::wrapArithmetic:
    case SendKind::saturateArithmetic: {
        const Node* lhs = nullptr;
        const Node* rhs = nullptr;
        if (auto binary = nodeCast<BinarySend>(node)) {
            lhs = binary->receiver;
            rhs = binary->argument;
        }
        else {
            auto keyword = static_cast<const KeywordSend*>(node);
            lhs = keyword->receiver;
            rhs = keyword->arguments[0];
        }
        OverflowMode mode = send.kind == SendKind::wrapArithmetic       ? OverflowMode::wrap
                            : send.kind == SendKind::saturateArithmetic ? OverflowMode::saturate
                                                                        : send.overflow;
        // A result that provably fits needs no overflow test (sema/ranges.h).
        if (mode != OverflowMode::wrap && sema::cannotOverflow(node, model_)) {
            mode = OverflowMode::wrap;
        }
        // Operands are emitted in separate statements: C++ leaves the order of call arguments
        // unspecified (MSVC goes right to left), and bob evaluates left to right.
        llvm::Value* left = emitAs(lhs, type);
        llvm::Value* right = emitAs(rhs, type);
        return arithmetic(send.op[0], left, right, type, mode);
    }
    case SendKind::step:
        return emitStep(node, send);
    case SendKind::bitwise: {
        auto binary = static_cast<const BinarySend*>(node);
        llvm::Value* a = emitAs(binary->receiver, type);
        llvm::Value* b = emitAs(binary->argument, type);
        return send.op == "and" ? builder_.CreateAnd(a, b) : send.op == "or" ? builder_.CreateOr(a, b) : builder_.CreateXor(a, b);
    }
    case SendKind::comparison: {
        auto binary = static_cast<const BinarySend*>(node);
        llvm::Value* left = emitAs(binary->receiver, type);
        llvm::Value* right = emitAs(binary->argument, type);
        if (sema::isPayloadEnum(type) || sema::isTuple(type)) {
            llvm::Value* equal = valuesEqual(left, right, type);
            return send.op == "=" ? equal : builder_.CreateNot(equal);
        }
        return compare(send.op, left, right, type);
    }
    case SendKind::logicalAnd:
    case SendKind::logicalOr: {
        auto binary = static_cast<const BinarySend*>(node);
        bool isAnd = send.kind == SendKind::logicalAnd;
        if (const auto* decided = model_.decidedCondition(binary->receiver)) {
            emitDecided(binary->receiver, *decided);
            return decided->value == isAnd ? emitAs(binary->argument, model_.types.boolType()) : builder_.getInt1(decided->value);
        }
        llvm::Value* left = emitAs(binary->receiver, model_.types.boolType());
        llvm::BasicBlock* leftBlock = builder_.GetInsertBlock();
        llvm::BasicBlock* rightBlock = llvm::BasicBlock::Create(context_, isAnd ? "and.rhs" : "or.rhs", function_);
        llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, isAnd ? "and.end" : "or.end", function_);
        if (isAnd) {
            builder_.CreateCondBr(left, rightBlock, merge);
        }
        else {
            builder_.CreateCondBr(left, merge, rightBlock);
        }
        builder_.SetInsertPoint(rightBlock);
        size_t mark = temporaries_.size();
        llvm::Value* right = emitAs(binary->argument, model_.types.boolType());
        flushTemporaries(mark);
        rightBlock = builder_.GetInsertBlock();
        builder_.CreateBr(merge);
        builder_.SetInsertPoint(merge);
        llvm::PHINode* phi = builder_.CreatePHI(builder_.getInt1Ty(), 2);
        phi->addIncoming(builder_.getInt1(!isAnd), leftBlock);
        phi->addIncoming(right, rightBlock);
        return phi;
    }
    case SendKind::negate:
        return negate(emitAs(static_cast<const UnarySend*>(node)->receiver, type), type, send.overflow);
    case SendKind::squareRoot:
        return builder_.CreateUnaryIntrinsic(llvm::Intrinsic::sqrt, emitAs(static_cast<const UnarySend*>(node)->receiver, type));
    case SendKind::absolute: {
        llvm::Value* value = emitAs(static_cast<const UnarySend*>(node)->receiver, type);
        if (sema::isFloating(type)) {
            return builder_.CreateUnaryIntrinsic(llvm::Intrinsic::fabs, value);
        }
        if (!type->isSigned) {
            return value;
        }
        llvm::Value* isNegative = builder_.CreateICmpSLT(value, llvm::ConstantInt::get(value->getType(), 0));
        llvm::BasicBlock* before = builder_.GetInsertBlock();
        llvm::BasicBlock* negative = llvm::BasicBlock::Create(context_, "abs.neg", function_);
        llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "abs.end", function_);
        builder_.CreateCondBr(isNegative, negative, merge);
        builder_.SetInsertPoint(negative);
        llvm::Value* negated = negate(value, type, send.overflow);
        negative = builder_.GetInsertBlock();
        builder_.CreateBr(merge);
        builder_.SetInsertPoint(merge);
        llvm::PHINode* phi = builder_.CreatePHI(value->getType(), 2);
        phi->addIncoming(value, before);
        phi->addIncoming(negated, negative);
        return phi;
    }
    case SendKind::boolNot:
        return builder_.CreateNot(emitAs(static_cast<const UnarySend*>(node)->receiver, type));
    case SendKind::conversion:
        return convert(emitAs(static_cast<const UnarySend*>(node)->receiver, type), type, send.resultType);
    case SendKind::minimum:
    case SendKind::maximum: {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* a = emitAs(keyword->receiver, type);
        llvm::Value* b = emitAs(keyword->arguments[0], type);
        llvm::Value* aIsLess = compare("<", a, b, type);
        return send.kind == SendKind::minimum ? builder_.CreateSelect(aIsLess, a, b) : builder_.CreateSelect(aIsLess, b, a);
    }
    case SendKind::shift: {
        auto binary = static_cast<const BinarySend*>(node);
        llvm::Value* value = emitAs(binary->receiver, type);
        llvm::Value* amount = emit(binary->argument);
        return shift(send.op == "shl", value, amount, type, model_.typeOf(binary->argument),
                     send.overflow);
    }
    case SendKind::coreCall: {
        std::vector<llvm::Value*> args{emitAs(sema::sendReceiver(node), type)};
        if (auto keyword = nodeCast<KeywordSend>(node)) {
            for (const Node* argument : keyword->arguments) {
                args.push_back(emitAs(argument, type));
            }
        }
        return builder_.CreateCall(coreFunction(send.core), args);
    }
    case SendKind::staticCall: {
        std::vector<llvm::Value*> args;
        if (auto keyword = nodeCast<KeywordSend>(node)) {
            for (size_t i = 0; i < send.target->params.size(); ++i) {
                args.push_back(emitAs(keyword->arguments[i], send.target->params[i]->type));
            }
        }
        appendFailureSlot(send.target, args);
        return builder_.CreateCall(callee(send.target), args);
    }
    case SendKind::failureHandler:
        return emit(static_cast<const KeywordSend*>(node)->receiver);
    case SendKind::contractCheck:
        return emitContractCheck(static_cast<const KeywordSend*>(node));
    case SendKind::vectorOperation:
        return emitVectorOperation(node, send);
    case SendKind::enumConstruct: {
        // Zeroed, then the tag, then the payload written through the payload area's address.
        auto layout = llvm::cast<llvm::StructType>(llvmType(send.resultType));
        llvm::Value* slot = entryAlloca(layout, send.enumInfo->name);
        builder_.CreateStore(llvm::Constant::getNullValue(layout), slot);
        builder_.CreateStore(llvm::ConstantInt::get(layout->getElementType(0), send.constant), builder_.CreateStructGEP(layout, slot, 0));
        if (auto keyword = nodeCast<KeywordSend>(node)) {
            const Type* payload = send.enumInfo->members[static_cast<size_t>(send.constant)].payload;
            builder_.CreateStore(emitOwnedAs(keyword->arguments[0], payload), builder_.CreateStructGEP(layout, slot, 1));
        }
        return builder_.CreateLoad(layout, slot);
    }
    case SendKind::recordConstructor: {
        auto keyword = static_cast<const KeywordSend*>(node);
        if (send.record->isUnion) {
            llvm::StructType* type = structType(send.record);
            llvm::Value* slot = entryAlloca(type, send.record->name);
            builder_.CreateStore(llvm::Constant::getNullValue(type), slot);
            builder_.CreateStore(emitAs(keyword->arguments[0], send.field->type), slot);
            return builder_.CreateLoad(type, slot);
        }
        // Zero first: bit-fields are merged into their unit, and C leaves no bits undefined.
        llvm::Value* value = llvm::Constant::getNullValue(structType(send.record));
        for (size_t i = 0; i < keyword->arguments.size(); ++i) {
            const sema::FieldInfo& field = send.record->fields[i];
            llvm::Value* argument = emitAs(keyword->arguments[i], field.type);
            unsigned slot = recordSlot(send.record, i);
            if (field.bitWidth != 0) {
                argument = insertBits(builder_.CreateExtractValue(value, {slot}), &field, argument);
            }
            value = builder_.CreateInsertValue(value, argument, {slot});
        }
        return value;
    }
    case SendKind::blockContext: {
        const sema::BlockContextInfo& context = model_.blockContexts.at(node->id);
        for (size_t i = 0; i < context.locals.size(); ++i) {
            const sema::LocalInfo* local = context.locals[i];
            llvm::Value* value = emitOwnedAs(context.initializers[i], local->type);
            // As for a declaration: each pass of a loop makes the block a new context.
            if (isBoxed(local) && !loops_.empty()) {
                allocateBox(local);
            }
            storeLocal(local, value);
        }
        return emit(static_cast<const KeywordSend*>(node)->receiver);
    }
    case SendKind::blockInvoke: {
        if (auto unary = nodeCast<UnarySend>(node)) {
            return emitInvoke(unary->receiver, {}, send.operandType);
        }
        auto keyword = static_cast<const KeywordSend*>(node);
        return emitInvoke(keyword->receiver, send.arguments, send.operandType);
    }
    case SendKind::inlineToDo: {
        auto keyword = static_cast<const KeywordSend*>(node);
        auto literal = static_cast<const BlockLiteral*>(keyword->arguments[1]);
        inlinedLoopBodies_.insert(&literal->statements);
        emitCountingLoop(model_.blockOf(literal)->params[0], keyword->receiver, keyword->arguments[0], literal->statements);
        locateEnd(literal);
        return nullptr;
    }
    case SendKind::inlineTimesRepeat:
        emitTimesRepeat(static_cast<const KeywordSend*>(node), type);
        return nullptr;
    case SendKind::interval:
        return nullptr;
    case SendKind::newObject:
        return builder_.CreateCall(newFunctions_.at(send.classInfo), {}, "new");
    case SendKind::constructObject:
        return emitConstruct(static_cast<const KeywordSend*>(node), send);
    case SendKind::classStaticCall:
    case SendKind::classVtableCall: {
        std::vector<llvm::Value*> args;
        if (send.target->self != nullptr) {
            args.push_back(receivingClass(sema::sendReceiver(node), send));
        }
        if (auto keyword = nodeCast<KeywordSend>(node)) {
            for (size_t i = 0; i < send.target->params.size(); ++i) {
                args.push_back(emitAs(keyword->arguments[i], send.target->params[i]->type));
            }
        }
        appendFailureSlot(send.target, args);
        const bool isSuper = send.target->self != nullptr && sema::sendReceiver(node)->kind == NodeKind::superExpr;
        if (isSuper && changesInDll(send.classInfo, send.target)) {
            llvm::Value* imp = slotOf(classGlobals_.at(send.classInfo), send.classInfo, send.target);
            return builder_.CreateCall(calledType(send.target), imp, args);
        }
        if (const sema::ClassInfo* elsewhere = isSuper ? nullptr : dllClassWith(send.classInfo, send.target)) {
            return builder_.CreateCall(dispatchFunction(elsewhere, send.target), args);
        }
        if (send.kind == SendKind::classVtableCall) {
            llvm::Value* imp = classTableEntry(args[0], abi::classTableFirstMessage + static_cast<uint32_t>(send.slot), "imp");
            return builder_.CreateCall(callee(send.target)->getFunctionType(), imp, args);
        }
        return builder_.CreateCall(callee(send.target), args);
    }
    case SendKind::extensionCall: {
        const Node* receiver = nullptr;
        std::vector<Node*> arguments;
        if (auto unary = nodeCast<UnarySend>(node)) {
            receiver = unary->receiver;
        }
        else {
            auto keyword = static_cast<const KeywordSend*>(node);
            receiver = keyword->receiver;
            arguments = keyword->arguments;
        }
        ChangedPlace place;
        if (send.target->isMutating) {
            place = openPlace(receiver);
        }
        std::vector<llvm::Value*> args{send.target->isMutating ? nullptr : emitAs(receiver, type)};
        for (size_t i = 0; i < send.target->params.size(); ++i) {
            args.push_back(emitAs(arguments[i], send.target->params[i]->type));
        }
        if (send.target->isMutating) {
            beginChange(place);
            args[0] = place.address;
        }
        appendFailureSlot(send.target, args);
        if (send.target->isMutating) {
            llvm::Value* result = builder_.CreateCall(callee(send.target), args);
            endChange(place, receiver);
            return result;
        }
        bool turn = send.takesTurn && !send.target->isAsync;
        if (turn) {
            enterTurn(args[0], send.classInfo, send.target->selector);
        }
        llvm::Value* result = builder_.CreateCall(callee(send.target), args);
        if (turn) {
            leaveTurn(args[0]);
        }
        return result;
    }
    case SendKind::directMethodCall:
    case SendKind::superCall:
    case SendKind::vtableCall:
    case SendKind::dynamicSend: {
        const Node* receiver = nullptr;
        std::vector<const Node*> arguments;
        if (auto unary = nodeCast<UnarySend>(node)) {
            receiver = unary->receiver;
        }
        else if (auto binary = nodeCast<BinarySend>(node)) {
            receiver = binary->receiver;
            arguments.push_back(binary->argument);
        }
        else {
            auto keyword = static_cast<const KeywordSend*>(node);
            receiver = keyword->receiver;
            arguments.assign(keyword->arguments.begin(), keyword->arguments.end());
        }
        llvm::Value* self = send.kind == SendKind::superCall ? selfValue() : emitAs(receiver, nullptr);
        std::vector<llvm::Value*> args{self};
        for (size_t i = 0; i < send.target->params.size(); ++i) {
            args.push_back(emitAs(arguments[i], send.target->params[i]->type));
        }
        appendFailureSlot(send.target, args);
        // From outside a @[shareable] object: wait for its turn around the call.
        // (An @[async] target queues on the object itself.)
        bool turn = send.takesTurn && !send.target->isAsync;
        if (turn) {
            enterTurn(self, send.classInfo, send.target->selector);
        }
        llvm::Value* result = emitInstanceCall(send, self, args);
        if (turn) {
            leaveTurn(self);
        }
        return result;
    }
    case SendKind::fieldGet: {
        auto unary = static_cast<const UnarySend*>(node);
        if (send.record != nullptr) {
            llvm::Value* record = emitAs(unary->receiver, model_.typeOf(unary->receiver));
            llvm::Value* member = builder_.CreateExtractValue(record, {recordSlot(send.record, send.field->index)}, send.field->name);
            return send.field->bitWidth != 0 ? extractBits(member, send.field) : member;
        }
        llvm::Value* object = emitAs(unary->receiver, nullptr);
        // A read from outside a @[shareable] object takes its turn, and answers a copy.
        if (send.takesTurn) {
            enterTurn(object, send.classInfo, send.field->name);
        }
        llvm::Value* address = fieldAddress(object, send.field);
        llvm::Value* value = nullptr;
        if (send.field->ownership != sema::Ownership::strong) {
            value = loadHeld(address, send.field->type, send.field->ownership, send.field->name);
        }
        else if (send.field->isAtomic) {
            value = atomicLoad(address, send.field->type);
        }
        else {
            value = builder_.CreateLoad(llvmType(send.field->type), address);
            if (sema::needsCleanup(send.field->type)) {
                retainValue(value, send.field->type);
            }
        }
        if (send.takesTurn) {
            leaveTurn(object);
        }
        return value;
    }
    case SendKind::fieldSet: {
        auto keyword = static_cast<const KeywordSend*>(node);
        llvm::Value* object = emitAs(keyword->receiver, nullptr);
        llvm::Value* value = emitOwnedAs(keyword->arguments[0], send.field->type);
        if (send.field->isAtomic) {
            atomicStore(value, fieldAddress(object, send.field));
            return nullptr;
        }
        storeHeld(fieldAddress(object, send.field), value, send.field->type, send.field->ownership);
        return nullptr;
    }
    case SendKind::referenceCompare: {
        auto binary = static_cast<const BinarySend*>(node);
        llvm::Value* a = emitAs(binary->receiver, nullptr);
        llvm::Value* b = emitAs(binary->argument, nullptr);
        return send.op == "=" ? builder_.CreateICmpEQ(a, b) : builder_.CreateICmpNE(a, b);
    }
    case SendKind::constantValue:
    case SendKind::metaInfo:
    case SendKind::metaFields:
    case SendKind::compilerDiagnostic:
        return emitCompileTimeSend(node, send);
    case SendKind::optionalCompare:
        return emitOptionalCompare(static_cast<const BinarySend*>(node), send);
    case SendKind::inlineIfNil:
        return emitInlinedIfNil(static_cast<const KeywordSend*>(node), send);
    case SendKind::optionalOr:
        return emitOptionalOr(static_cast<const KeywordSend*>(node), send);
    case SendKind::cFunctionInvoke:
        return emitCFunctionInvoke(node, send);
    case SendKind::portFromInteger:
    case SendKind::portCast:
    case SendKind::portIn:
    case SendKind::portOut:
    case SendKind::portAdvance:
    case SendKind::portToInteger:
    case SendKind::cpuInstruction:
    case SendKind::interruptEntry:
        return emitHardwareSend(node, send);
    case SendKind::ioOperation:
        return emitIoSend(node, send);
    case SendKind::executorOperation:
        return emitExecutorSend(node, send);
    case SendKind::taskOperation:
        return emitTaskSend(node, send);
    case SendKind::lockOperation:
    case SendKind::deferredSend:
        return emitLockSend(node, send);
    default:
        if (llvm::Value* value = emitEnumSend(node, send)) {
            return value;
        }
        if (llvm::Value* value = emitBitSetSend(node, send)) {
            return value;
        }
        if (llvm::Value* value = emitStringSend(node, send)) {
            return value;
        }
        if (llvm::Value* value = emitReflectionSend(node, send)) {
            return value;
        }
        if (llvm::Value* value = emitPointerSend(node, send)) {
            return value;
        }
        return emitContainerSend(node, send);
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// blocks

llvm::Function* Generator::emitBlockFunction(const sema::BlockInfo* info)
{
    llvm::Function* savedFunction = function_;
    const sema::BlockInfo* savedBlock = block_;
    llvm::Value* savedEnvironment = environment_;
    auto savedSlots = std::move(slots_);
    auto savedLoops = std::move(loops_);
    auto savedExits = std::move(inlinedExits_);
    inlinedExits_.clear();
    auto savedScopes = std::move(scopes_);
    scopes_.clear();
    auto savedFunctionLocals = std::move(functionLocals_);
    functionLocals_.assign(info->locals.begin(), info->locals.end());
    const FailingExit* savedFailingExit = failingExit_;
    failingExit_ = nullptr;
    auto savedGroups = std::move(groups_);
    groups_.clear();
    auto savedTemporaries = std::move(temporaries_);
    auto savedStack = std::move(stackSlots_);
    stackSlots_.clear();
    temporaries_.clear();
    llvm::Value* savedFailureSlot = failureSlot_;
    llvm::BasicBlock* savedErrorBlock = errorBlock_;
    failureSlot_ = nullptr;
    errorBlock_ = nullptr;
    auto savedFrames = std::move(contractFrames_);
    contractFrames_.clear();
    llvm::IRBuilderBase::InsertPoint savedPoint = builder_.saveIP();
    KeepLocation keep(builder_);

    const Type* blockType = info->type;
    function_ = llvm::Function::Create(blockFunctionType(blockType), llvm::GlobalValue::InternalLinkage, info->symbolName, module_.get());
    if (model_.borrowedBlocks.count(info) != 0) {
        borrowedFunctions_.insert(function_);
    }
    block_ = info;
    environment_ = function_->getArg(0);
    environment_->setName("env");
    slots_.clear();
    loops_.clear();
    describeFunction(function_, "[] in " + debugName(message_), info->node->range, false, debugSignature(blockType->result, blockType->params),
                     info->node->statements.empty() ? info->node->range : info->node->statements.front()->range);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function_));

    createSlots(info->locals);
    for (size_t i = 0; i < info->params.size(); ++i) {
        builder_.CreateStore(function_->getArg(static_cast<unsigned>(i + 1)), slots_.lookup(info->params[i]));
    }
    if (const auto needs = model_.blockExecutors.find(info); needs != model_.blockExecutors.end()) {
        // It can trap, and then this is where.
        locate(info->node);
        for (const auto& [executor, name] : needs->second) {
            requireExecutor(executor, name);
        }
    }
    allocateStackObjects(message_, info);
    for (const sema::LocalInfo* local : info->captures) {
        describeLocal(local);
    }

    const sema::ForDoInfo* savedForDo = forDoBlock_;
    auto forDo = model_.forDoBlocks.find(info);
    forDoBlock_ = forDo != model_.forDoBlocks.end() ? forDo->second : nullptr;
    llvm::Value* result = nullptr;
    if (forDoBlock_ != nullptr) {
        emitForDoBody(info);
    }
    else {
        emitStatements(info->node->statements);
    }
    forDoBlock_ = savedForDo;
    locateEnd(info->node);
    if (!blockTerminated()) {
        if (blockType->result->kind == TypeKind::voidType) {
            emitReturn(nullptr);
        }
        else if (result != nullptr) {
            emitReturn(result);
        }
        else {
            // Every path returned (the analyzer checked), so this end can't be reached.
            builder_.CreateUnreachable();
        }
    }

    llvm::Function* function = function_;
    function_ = savedFunction;
    block_ = savedBlock;
    environment_ = savedEnvironment;
    slots_ = std::move(savedSlots);
    loops_ = std::move(savedLoops);
    inlinedExits_ = std::move(savedExits);
    scopes_ = std::move(savedScopes);
    functionLocals_ = std::move(savedFunctionLocals);
    failingExit_ = savedFailingExit;
    groups_ = std::move(savedGroups);
    temporaries_ = std::move(savedTemporaries);
    stackSlots_ = std::move(savedStack);
    failureSlot_ = savedFailureSlot;
    errorBlock_ = savedErrorBlock;
    contractFrames_ = std::move(savedFrames);
    builder_.restoreIP(savedPoint);
    return function;
}

// Emits a block body in the current function; returns the value of its last
// expression converted to `resultType`, or null when there's no result.
llvm::Value* Generator::emitInlinedBody(const BlockLiteral* literal, const Type* resultType)
{
    const std::vector<Node*>& statements = literal->statements;
    bool wantsValue = resultType != nullptr && resultType->kind != TypeKind::voidType;
    auto last = statements.empty() ? nullptr : nodeCast<ExpressionStmt>(statements.back());
    if (!wantsValue || last == nullptr) {
        emitStatements(statements);
        return nullptr;
    }
    KeepLocation keep(builder_);
    openScope(&statements);
    for (size_t i = 0; i + 1 < statements.size(); ++i) {
        emitStatement(statements[i]);
    }
    ensureLiveBlock();
    locate(last);
    // The value is computed (owned) before the scope's variables go.
    llvm::Value* value = sema::needsCleanup(resultType) ? emitOwnedAs(last->expression, resultType) : emitAs(last->expression, resultType);
    locateEnd(statements);
    closeScope();
    return value;
}

llvm::Value* Generator::emitInlinedBlock(const BlockLiteral* literal, const Type* resultType)
{
    return emitInlinedStatements(literal->statements, resultType);
}

llvm::Value* Generator::emitInlinedStatements(const std::vector<Node*>& statements, const Type* resultType)
{
    bool hasValue = resultType != nullptr && sema::canonical(resultType)->kind != TypeKind::voidType;
    InlinedExit target;
    target.exit = llvm::BasicBlock::Create(context_, "block.end", function_);
    target.slot = hasValue ? entryAlloca(llvmType(resultType), "block.value") : nullptr;
    target.result = resultType;
    target.scopes = scopes_.size();
    target.groups = groups_.size();
    target.temporaries = temporaries_.size();
    inlinedExits_.push_back(target);
    emitStatements(statements);
    inlinedExits_.pop_back();
    if (!blockTerminated()) {
        if (hasValue) {
            // Every path returns (the analyzer checked), so this end can't be reached.
            builder_.CreateUnreachable();
        }
        else {
            leaveBody(target.exit, statements);
        }
    }
    builder_.SetInsertPoint(target.exit);
    return hasValue ? builder_.CreateLoad(llvmType(resultType), target.slot, "block.result") : nullptr;
}

void Generator::emitInlinedLeave(llvm::Value* owned)
{
    const InlinedExit& target = inlinedExits_.back();
    if (owned != nullptr && target.slot != nullptr) {
        builder_.CreateStore(owned, target.slot);
    }
    // Only what the block opened is left; the groups and temporaries around it stay for its end.
    size_t group = groups_.size();
    for (size_t i = scopes_.size(); i-- > target.scopes;) {
        cleanScope(i, nullptr);
        while (group > target.groups && groups_[group - 1].scopes >= i) {
            leaveGroup(groups_[--group]);
        }
    }
    while (group > target.groups) {
        leaveGroup(groups_[--group]);
    }
    for (size_t i = temporaries_.size(); i-- > target.temporaries;) {
        releaseValue(temporaries_[i].value, temporaries_[i].type);
    }
    builder_.CreateBr(target.exit);
}

void Generator::emitLoopBody(const std::vector<Node*>& body)
{
    if (inlinedLoopBodies_.erase(&body) == 0) {
        emitStatements(body);
        return;
    }
    emitInlinedStatements(body, nullptr);
}

llvm::Value* Generator::emitInvoke(const Node* receiver, const std::vector<Node*>& arguments, const Type* blockType)
{
    llvm::Value* block = emitAs(receiver, nullptr);
    llvm::Value* function = builder_.CreateExtractValue(block, {0}, "block.fn");
    std::vector<llvm::Value*> args{builder_.CreateExtractValue(block, {1}, "block.env")};
    for (size_t i = 0; i < arguments.size(); ++i) {
        args.push_back(emitAs(arguments[i], blockType->params[i]));
    }
    return builder_.CreateCall(blockFunctionType(blockType), function, args);
}

// The case statement's code, each arm storing its owned value in one slot.
llvm::Value* Generator::emitCaseExpression(const CaseExpr* expression)
{
    const Type* type = model_.typeOf(expression);
    CaseValueSlot value{expression->cases, type, entryAlloca(llvmType(type), "casex")};
    CaseValueSlot* saved = caseValue_;
    caseValue_ = &value;
    emitCase(expression->cases);
    caseValue_ = saved;
    ensureLiveBlock();   // a decided case may only fail
    return builder_.CreateLoad(llvmType(type), value.slot, "casex.value");
}

void Generator::emitCaseBody(const CaseStmt* statement, const std::vector<Node*>& statements)
{
    if (caseValue_ == nullptr || caseValue_->statement != statement) {
        emitStatements(statements);
        return;
    }
    emitCaseValue(statements.front());
}

void Generator::emitCaseValue(const Node* arm)
{
    CaseValueSlot* value = caseValue_;
    caseValue_ = nullptr;
    KeepLocation keep(builder_);
    locate(arm);
    if (arm->kind == NodeKind::failStmt) {
        emitStatement(arm);
    }
    else {
        size_t mark = temporaries_.size();
        llvm::Value* result = emitOwnedAs(arm, value->type);
        flushTemporaries(mark);
        builder_.CreateStore(result, value->slot);
    }
    caseValue_ = value;
}

// Each arm's value is owned and converted to the expression's type, so the result is owned.
llvm::Value* Generator::emitIfExpression(const IfExpr* expression)
{
    const Type* resultType = model_.typeOf(expression);
    if (const auto* decided = model_.decidedCondition(expression->condition)) {
        emitDecided(expression->condition, *decided);
        const Node* value = decided->value ? expression->thenValue : expression->elseValue;
        KeepLocation keep(builder_);
        locate(value);
        if (value->kind == NodeKind::failStmt) {
            emitStatement(value);
            ensureLiveBlock();
            return llvm::UndefValue::get(llvmType(resultType));
        }
        return emitOwnedAs(value, resultType);
    }
    llvm::Value* condition = emitAs(expression->condition, model_.types.boolType());
    llvm::BasicBlock* thenBlock = llvm::BasicBlock::Create(context_, "ifx.then", function_);
    llvm::BasicBlock* elseBlock = llvm::BasicBlock::Create(context_, "ifx.else", function_);
    llvm::BasicBlock* merge = llvm::BasicBlock::Create(context_, "ifx.end", function_);
    builder_.CreateCondBr(condition, thenBlock, elseBlock);

    std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> incoming;
    auto arm = [&](llvm::BasicBlock* start, const Node* value) {
        builder_.SetInsertPoint(start);
        KeepLocation keep(builder_);
        locate(value);
        size_t mark = temporaries_.size();
        llvm::Value* result = nullptr;
        if (value->kind == NodeKind::failStmt) {
            emitStatement(value);
        }
        else {
            result = emitOwnedAs(value, resultType);
        }
        flushTemporaries(mark);
        if (!blockTerminated()) {
            incoming.push_back({result, builder_.GetInsertBlock()});
            builder_.CreateBr(merge);
        }
    };
    arm(thenBlock, expression->thenValue);
    arm(elseBlock, expression->elseValue);

    builder_.SetInsertPoint(merge);
    if (incoming.empty()) {
        builder_.CreateUnreachable();
        llvm::BasicBlock* dead = llvm::BasicBlock::Create(context_, "ifx.dead", function_);
        builder_.SetInsertPoint(dead);
        return llvm::UndefValue::get(llvmType(resultType));
    }
    llvm::PHINode* phi = builder_.CreatePHI(llvmType(resultType), static_cast<unsigned>(incoming.size()), "ifx");
    for (const auto& [value, from] : incoming) {
        phi->addIncoming(value, from);
    }
    return phi;
}

void Generator::emitTimesRepeat(const KeywordSend* send, const Type* countType)
{
    auto literal = static_cast<const BlockLiteral*>(send->arguments[0]);
    llvm::Value* count = emitAs(send->receiver, countType);
    llvm::Type* counterType = llvmType(countType);
    llvm::AllocaInst* counter = entryAlloca(counterType, "times");
    builder_.CreateStore(llvm::ConstantInt::get(counterType, 0), counter);

    llvm::BasicBlock* condition = llvm::BasicBlock::Create(context_, "times.cond", function_);
    llvm::BasicBlock* body = llvm::BasicBlock::Create(context_, "times.body", function_);
    llvm::BasicBlock* increment = llvm::BasicBlock::Create(context_, "times.inc", function_);
    llvm::BasicBlock* exit = llvm::BasicBlock::Create(context_, "times.end", function_);
    builder_.CreateBr(condition);

    builder_.SetInsertPoint(condition);
    llvm::Value* done = builder_.CreateLoad(counterType, counter);
    llvm::Value* more = countType->isSigned ? builder_.CreateICmpSLT(done, count) : builder_.CreateICmpULT(done, count);
    builder_.CreateCondBr(more, body, exit);

    builder_.SetInsertPoint(body);
    pushLoop(exit, increment);
    emitInlinedStatements(literal->statements, nullptr);
    loops_.pop_back();
    if (!blockTerminated()) {
        builder_.CreateBr(increment);
    }

    builder_.SetInsertPoint(increment);
    builder_.CreateStore(builder_.CreateAdd(builder_.CreateLoad(counterType, counter), llvm::ConstantInt::get(counterType, 1)), counter);
    builder_.CreateBr(condition);

    builder_.SetInsertPoint(exit);
}

// ---------------------------------------------------------------------------
// arithmetic

void Generator::trapIf(llvm::Value* condition, abi::TrapReason reason, const Node* at)
{
    if (auto known = llvm::dyn_cast<llvm::ConstantInt>(condition); known != nullptr && known->isZero()) {
        return;
    }
    KeepLocation keep(builder_);
    llvm::BasicBlock* continuation = llvm::BasicBlock::Create(context_, "cont", function_);
    llvm::BasicBlock* trap = llvm::BasicBlock::Create(context_, "trap", function_, continuation);
    trapBlocks_.push_back(trap);
    builder_.CreateCondBr(condition, trap, continuation);
    builder_.SetInsertPoint(trap);
    locate(at);
    llvm::CallInst* call = builder_.CreateCall(trapFunction_, {builder_.getInt32(static_cast<int32_t>(reason))});
    call->setDoesNotReturn();
    builder_.CreateUnreachable();
    builder_.SetInsertPoint(continuation);
}

llvm::Value* Generator::minValue(const Type* type)
{
    unsigned bits = type->bits;
    return llvm::ConstantInt::get(context_, type->isSigned ? llvm::APInt::getSignedMinValue(bits) : llvm::APInt::getMinValue(bits));
}

llvm::Value* Generator::maxValue(const Type* type)
{
    unsigned bits = type->bits;
    return llvm::ConstantInt::get(context_, type->isSigned ? llvm::APInt::getSignedMaxValue(bits) : llvm::APInt::getMaxValue(bits));
}

llvm::Value* Generator::arithmetic(char op, llvm::Value* a, llvm::Value* b, const Type* type, OverflowMode mode)
{
    if (sema::isFloating(type)) {
        switch (op) {
        case '+':
            return builder_.CreateFAdd(a, b);
        case '-':
            return builder_.CreateFSub(a, b);
        case '*':
            return builder_.CreateFMul(a, b);
        default:
            return builder_.CreateFDiv(a, b);
        }
    }
    if (op == '/' || op == '%') {
        return divide(op, a, b, type, mode);
    }

    bool isSigned = type->isSigned;
    if (mode == OverflowMode::wrap) {
        return op == '+' ? builder_.CreateAdd(a, b) : op == '-' ? builder_.CreateSub(a, b) : builder_.CreateMul(a, b);
    }
    if (mode == OverflowMode::saturate && op != '*') {
        llvm::Intrinsic::ID id = op == '+' ? (isSigned ? llvm::Intrinsic::sadd_sat : llvm::Intrinsic::uadd_sat)
                                           : (isSigned ? llvm::Intrinsic::ssub_sat : llvm::Intrinsic::usub_sat);
        return builder_.CreateBinaryIntrinsic(id, a, b);
    }

    llvm::Intrinsic::ID id = llvm::Intrinsic::not_intrinsic;
    if (op == '+') {
        id = isSigned ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow;
    }
    else if (op == '-') {
        id = isSigned ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow;
    }
    else {
        id = isSigned ? llvm::Intrinsic::smul_with_overflow : llvm::Intrinsic::umul_with_overflow;
    }
    llvm::Value* pair = builder_.CreateBinaryIntrinsic(id, a, b);
    llvm::Value* result = builder_.CreateExtractValue(pair, {0});
    llvm::Value* overflowed = builder_.CreateExtractValue(pair, {1});
    if (mode == OverflowMode::trap) {
        trapIf(overflowed, abi::TrapReason::integerOverflow);
        return result;
    }
    llvm::Value* saturated = maxValue(type);
    if (isSigned) {
        llvm::Value* signsDiffer = builder_.CreateICmpSLT(builder_.CreateXor(a, b), llvm::ConstantInt::get(a->getType(), 0));
        saturated = builder_.CreateSelect(signsDiffer, minValue(type), maxValue(type));
    }
    return builder_.CreateSelect(overflowed, saturated, result);
}

llvm::Value* Generator::divide(char op, llvm::Value* a, llvm::Value* b, const Type* type, OverflowMode mode)
{
    llvm::Value* zero = llvm::ConstantInt::get(b->getType(), 0);
    trapIf(builder_.CreateICmpEQ(b, zero), abi::TrapReason::divideByZero);
    if (!type->isSigned) {
        return op == '/' ? builder_.CreateUDiv(a, b) : builder_.CreateURem(a, b);
    }
    if (auto known = llvm::dyn_cast<llvm::ConstantInt>(b); known != nullptr && !known->isMinusOne()) {
        return op == '/' ? builder_.CreateSDiv(a, b) : builder_.CreateSRem(a, b);
    }
    llvm::Value* special = builder_.CreateAnd(builder_.CreateICmpEQ(a, minValue(type)),
                                              builder_.CreateICmpEQ(b, llvm::ConstantInt::getSigned(b->getType(), -1)));
    if (mode == OverflowMode::trap && op == '/') {
        trapIf(special, abi::TrapReason::integerOverflow);
        return builder_.CreateSDiv(a, b);
    }
    llvm::Value* safeDivisor = builder_.CreateSelect(special, llvm::ConstantInt::get(b->getType(), 1), b);
    if (op == '%') {
        return builder_.CreateSelect(special, zero, builder_.CreateSRem(a, safeDivisor));
    }
    llvm::Value* quotient = builder_.CreateSDiv(a, safeDivisor);
    return builder_.CreateSelect(special, mode == OverflowMode::wrap ? minValue(type) : maxValue(type), quotient);
}

llvm::Value* Generator::negate(llvm::Value* value, const Type* type, OverflowMode mode)
{
    if (sema::isFloating(type)) {
        return builder_.CreateFNeg(value);
    }
    return arithmetic('-', llvm::ConstantInt::get(value->getType(), 0), value, type, mode);
}

llvm::Value* Generator::compare(const std::string& op, llvm::Value* a, llvm::Value* b, const Type* type)
{
    if (sema::isFloating(type)) {
        if (op == "=") {
            return builder_.CreateFCmpOEQ(a, b);
        }
        if (op == "<>") {
            return builder_.CreateFCmpUNE(a, b);
        }
        if (op == "<") {
            return builder_.CreateFCmpOLT(a, b);
        }
        if (op == "<=") {
            return builder_.CreateFCmpOLE(a, b);
        }
        if (op == ">") {
            return builder_.CreateFCmpOGT(a, b);
        }
        return builder_.CreateFCmpOGE(a, b);
    }
    bool isSigned = type->isSigned;
    if (op == "=") {
        return builder_.CreateICmpEQ(a, b);
    }
    if (op == "<>") {
        return builder_.CreateICmpNE(a, b);
    }
    if (op == "<") {
        return isSigned ? builder_.CreateICmpSLT(a, b) : builder_.CreateICmpULT(a, b);
    }
    if (op == "<=") {
        return isSigned ? builder_.CreateICmpSLE(a, b) : builder_.CreateICmpULE(a, b);
    }
    if (op == ">") {
        return isSigned ? builder_.CreateICmpSGT(a, b) : builder_.CreateICmpUGT(a, b);
    }
    return isSigned ? builder_.CreateICmpSGE(a, b) : builder_.CreateICmpUGE(a, b);
}

// Explicit `asT` conversions. Narrowing or sign-changing integer conversions and
// real-to-integer conversions are checked and trap when the value doesn't fit.
llvm::Value* Generator::convert(llvm::Value* value, const Type* from, const Type* to)
{
    if (from == to) {
        return value;
    }
    llvm::Type* target = llvmType(to);
    if (sema::isInteger(from) && sema::isInteger(to)) {
        if (sema::canWiden(from, to)) {
            return widen(value, from, to);
        }
        llvm::Type* wide = builder_.getIntNTy(128);
        llvm::Value* extended = from->isSigned ? builder_.CreateSExt(value, wide) : builder_.CreateZExt(value, wide);
        llvm::APInt low = to->isSigned ? llvm::APInt::getSignedMinValue(to->bits).sext(128) : llvm::APInt(128, 0);
        llvm::APInt high = to->isSigned ? llvm::APInt::getSignedMaxValue(to->bits).sext(128) : llvm::APInt::getMaxValue(to->bits).zext(128);
        llvm::Value* inRange = builder_.CreateAnd(builder_.CreateICmpSGE(extended, llvm::ConstantInt::get(context_, low)),
                                                  builder_.CreateICmpSLE(extended, llvm::ConstantInt::get(context_, high)));
        trapIf(builder_.CreateNot(inRange), abi::TrapReason::conversionOutOfRange);
        if (to->bits < from->bits) {
            return builder_.CreateTrunc(value, target);
        }
        if (to->bits > from->bits) {
            return from->isSigned ? builder_.CreateSExt(value, target) : builder_.CreateZExt(value, target);
        }
        return value;
    }
    if (sema::isInteger(from) && sema::isReal(to)) {
        return from->isSigned ? builder_.CreateSIToFP(value, target) : builder_.CreateUIToFP(value, target);
    }
    if ((sema::isReal(from) && sema::isReal(to)) || (sema::isVector(from) && sema::isVector(to))) {
        return to->bits > from->bits ? builder_.CreateFPExt(value, target) : builder_.CreateFPTrunc(value, target);
    }
    llvm::Value* real = from->bits == 32 ? builder_.CreateFPExt(value, builder_.getDoubleTy()) : value;
    llvm::Type* doubleType = builder_.getDoubleTy();
    llvm::Value* aboveLow = nullptr;
    double upper = std::ldexp(1.0, static_cast<int>(to->isSigned ? to->bits - 1 : to->bits));
    if (to->isSigned) {
        double low = -std::ldexp(1.0, static_cast<int>(to->bits - 1));
        aboveLow = to->bits < 64 ? builder_.CreateFCmpOGT(real, llvm::ConstantFP::get(doubleType, low - 1.0))
                                 : builder_.CreateFCmpOGE(real, llvm::ConstantFP::get(doubleType, low));
    }
    else {
        aboveLow = builder_.CreateFCmpOGT(real, llvm::ConstantFP::get(doubleType, -1.0));
    }
    llvm::Value* belowHigh = builder_.CreateFCmpOLT(real, llvm::ConstantFP::get(doubleType, upper));
    trapIf(builder_.CreateNot(builder_.CreateAnd(aboveLow, belowHigh)), abi::TrapReason::conversionOutOfRange);
    return to->isSigned ? builder_.CreateFPToSI(real, target) : builder_.CreateFPToUI(real, target);
}

llvm::Value* Generator::shift(bool left, llvm::Value* value, llvm::Value* amount, const Type* type, const Type* amountType,
                              OverflowMode mode)
{
    llvm::Value* tooFar = amountType->isSigned
                              ? builder_.CreateOr(builder_.CreateICmpSLT(amount, llvm::ConstantInt::get(amount->getType(), 0)),
                                                  builder_.CreateICmpSGE(amount, llvm::ConstantInt::get(amount->getType(), type->bits)))
                              : builder_.CreateICmpUGE(amount, llvm::ConstantInt::get(amount->getType(), type->bits));
    trapIf(tooFar, abi::TrapReason::shiftOutOfRange);
    llvm::Value* count = builder_.CreateZExtOrTrunc(amount, value->getType());
    if (!left) {
        return type->isSigned ? builder_.CreateAShr(value, count) : builder_.CreateLShr(value, count);
    }
    llvm::Value* shifted = builder_.CreateShl(value, count);
    if (mode == OverflowMode::wrap) {
        return shifted;
    }
    llvm::Value* back = type->isSigned ? builder_.CreateAShr(shifted, count) : builder_.CreateLShr(shifted, count);
    llvm::Value* lost = builder_.CreateICmpNE(back, value);
    if (mode == OverflowMode::trap) {
        trapIf(lost, abi::TrapReason::integerOverflow);
        return shifted;
    }
    llvm::Value* saturated = maxValue(type);
    if (type->isSigned) {
        saturated = builder_.CreateSelect(builder_.CreateICmpSLT(value, llvm::ConstantInt::get(value->getType(), 0)), minValue(type), maxValue(type));
    }
    return builder_.CreateSelect(lost, saturated, shifted);
}

}

namespace bob::codegen {

std::unique_ptr<llvm::Module> generateModule(const ast::Unit* unit, const sema::SemanticModel& model, llvm::LLVMContext& context,
                                             const std::string& dataLayout, const GenerateOptions& options)
{
    detail::Generator generator(model, context, dataLayout);
    generator.shared_ = options;
    return generator.run(unit);
}

void dropComdats(llvm::Module& module)
{
    for (llvm::GlobalObject& global : module.global_objects()) {
        global.setComdat(nullptr);
    }
}

}
